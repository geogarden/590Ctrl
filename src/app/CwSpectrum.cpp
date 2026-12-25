#include "CwSpectrum.h"
#include "CwPalette.h"
#include <QLinearGradient>

#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr double kStepHz = 5;
constexpr float kFallDb = 1.25f;     // dB per frame for the upper trace only (25 fps)
constexpr float kMinSpanDb = 36;       // noise stays low in the display until a signal stands this far above it
constexpr float kBelowFloorDb = 4;
constexpr float kHeadroomDb = 3;
constexpr float kQuietestFloorDb = -100;
constexpr int kLabelStepHz = 400;
constexpr int kTickStepHz = 100;

// At narrow widths the global noise estimate includes the receiver stopband.
// Limit visible depth below the recent peak and keep bright marks coloured.
double waterfallLevel(float db, float floor, float peak, int widthHz)
{
    const double narrow = std::clamp((400.0 - widthHz) / 350.0, 0.0, 1.0);
    const double depth = 36.0 - 12.0 * narrow;
    const double black = std::max(floor - 5.0, peak - depth);
    const double ceiling = 0.84 - 0.18 * narrow;
    return ceiling * std::clamp((db - black) / std::max(20.0, peak - black), 0.0, 1.0);
}


bool inTxBand(double hz, int pitch)
{
    return pitch > 0 && std::abs(hz - pitch) <= 25.0;
}

QRgb amber(double level, double brightness)
{
    const double v = std::clamp(level, 0.0, 1.0) * brightness;
    return qRgb(qRound(2 + 253 * v), qRound(14 + 173 * v * v), qRound(40 + 35 * v * v));
}

}   // namespace

CwSpectrum::CwSpectrum(QWidget *parent)
    : QWidget(parent), m_spectrum(kLowHz, kHighHz, kStepHz), m_trace(size_t(m_spectrum.bins()), 0.f)
{
    m_audioTimeout.setSingleShot(true);
    connect(&m_audioTimeout, &QTimer::timeout, this, [this] {
        m_audioStatus = tr("brak danych audio");
        update();
    });
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setToolTip(tr("The audio being received, %1 to %2 Hz. The amber line is the CW pitch: tune until the signal's "
                  "peak sits on it.")
                   .arg(kLowHz)
                   .arg(kHighHz));
}

QSize CwSpectrum::sizeHint() const
{
    return {260, 190};
}

QSize CwSpectrum::minimumSizeHint() const
{
    return {160, 108};
}

void CwSpectrum::setTxBrightness(int percent)
{
    m_txLight = std::clamp(percent, 10, 100) / 100.0;
    update();
}

void CwSpectrum::setPitchHz(int hz)
{
    if (hz == m_pitchHz)
        return;
    m_pitchHz = hz;
    if (m_tx) m_scaled = false;
    update();
}

void CwSpectrum::start()
{
    m_message.clear();
    if (!m_running) {
        m_running = true;
        m_audioStatus = tr("oczekiwanie");
        m_audioTimeout.start(800);
        m_scaled = false;
        m_spectrum.reset();
        m_waterfall = QImage(m_spectrum.bins(), 200, QImage::Format_RGB32);
        m_waterfall.fill(cwPalette::ramp[0]);
        m_inactiveWaterfall = m_waterfall.copy();
        m_rowFrame = 0;
    }
    update();
}

void CwSpectrum::stop(const QString &message)
{
    m_audioTimeout.stop();
    m_running = false;
    m_message = message;
    update();
}

void CwSpectrum::setTransmitting(bool tx)
{
    if (tx != m_tx) {
        m_audioStatus = tr("oczekiwanie");
        if (m_running) m_audioTimeout.start(800);
        // Pause the opposite history, so transmitting never scrolls away RX.
        m_waterfall.swap(m_inactiveWaterfall);
        m_rowFrame = 0;
        m_tx = tx;
        m_scaled = false;
        m_spectrum.reset();
        update();
    }
}

void CwSpectrum::addSamples(const float *samples, qsizetype count, int widthHz, bool tx)
{
    if (!m_running || count <= 0) return;
    setTransmitting(tx);
    m_audioTimeout.start(800);
    float amplitude = 0.f;
    for (qsizetype i = 0; i < count; ++i)
        amplitude = std::max(amplitude, std::abs(samples[i]));
    if (amplitude <= 1e-6f) {
        m_audioStatus = tr("cisza audio");
        update();
        if (!tx) return;  // USB mute must not scroll away the RX history.
    } else {
        m_audioStatus = tr("%1 dBFS").arg(qRound(20.0 * std::log10(amplitude)));
    }
    if (!m_spectrum.push(samples, count))
        return;
    const std::vector<float> &levels = m_spectrum.levels();

    // The noise level: most of the band is noise, a signal only a few steps.
    std::vector<float> sorted = levels;
    const auto middle = sorted.begin() + qsizetype(sorted.size()) * 7 / 10;
    std::nth_element(sorted.begin(), middle, sorted.end());
    const float floor = std::max(*middle, m_tx ? kQuietestFloorDb : -125.f);
    float peak = *std::max_element(levels.begin(), levels.end());
    if (m_tx) {
        // Only the display is filtered. Do not feed masked audio to the decoder.
        peak = floor;
        for (int i = 0; i < m_spectrum.bins(); ++i)
            if (inTxBand(m_spectrum.frequency(i), m_pitchHz))
                peak = std::max(peak, levels[size_t(i)]);
    }
    if (!m_tx && peak <= -125.f) {
        update();
        return;
    }
    if (widthHz <= 0) widthHz = 400;
    if (!m_scaled || widthHz != m_waterWidth) {
        m_waterWidth = widthHz;
        m_waterPeak = peak;
    } else {
        // Slow release across key-up gaps, immediate attack on the next mark.
        m_waterPeak = std::max(peak, m_waterPeak - 0.35f);
        // A loud sidetone leaking into the first RX frame must not mask weak signals.
        if (!m_tx) m_waterPeak = std::min(m_waterPeak, peak + 15.f);
    }
    if (!m_scaled) {
        m_scaled = true;
        m_floor = floor;
        m_top = peak;
        m_trace = levels;
    } else {
        m_floor += 0.05f * (floor - m_floor);
        m_top = std::max(peak, m_top - 0.25f);   // holds through the spaces in the keying
        for (size_t i = 0; i < levels.size(); ++i)
            m_trace[i] = std::max(levels[i], m_trace[i] - kFallDb);
    }
    if (!m_waterfall.isNull()) {
        auto *bits = m_waterfall.bits();
        const auto stride = m_waterfall.bytesPerLine();
        // Keep the strongest colour per bin across three frames (~24 s at 25 fps).
        if (m_rowFrame == 0)
            std::memmove(bits + stride, bits, size_t(stride * (m_waterfall.height() - 1)));
        auto *row = reinterpret_cast<QRgb *>(bits);
        for (int i = 0; i < m_waterfall.width(); ++i) {
            const QRgb previous = row[i];
            if (m_tx) {
                const double base = std::max(m_floor + 6.f, m_waterPeak - 24.f);
                const double level = (levels[size_t(i)] - base) / std::max(14.0, m_waterPeak - base);
                row[i] = inTxBand(m_spectrum.frequency(i), m_pitchHz) ? amber(level, m_txLight)
                                                                     : cwPalette::ramp[0];
            } else {
                row[i] = cwPalette::color(waterfallLevel(levels[size_t(i)], m_floor, m_waterPeak, widthHz));
            }
            if (m_rowFrame && qGray(previous) > qGray(row[i]))
                row[i] = previous;
        }
        m_rowFrame = (m_rowFrame + 1) % 3;
    }
    update();
}

void CwSpectrum::showEvent(QShowEvent *event)
{
    QWidget::showEvent(event);
    emit shownChanged();
}

void CwSpectrum::hideEvent(QHideEvent *event)
{
    QWidget::hideEvent(event);
    emit shownChanged();
}

void CwSpectrum::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QPalette pal = palette();
    const QColor line = pal.color(QPalette::Dark);
    const QColor dim = pal.color(QPalette::PlaceholderText);

    // The same box as the decoded text beside it.
    const QRectF box = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
    p.setPen(QPen(line, 1));
    p.setBrush(pal.color(QPalette::Base));
    p.drawRoundedRect(box, 4, 4);

    QFont small = font();
    small.setPointSizeF(small.pointSizeF() * 0.8);
    p.setFont(small);
    const QFontMetrics metrics(small);
    const int scaleHeight = metrics.height() + 5;
    const QRectF plot = box.adjusted(1, 4, -1, -scaleHeight);
    // Give each side of the CW pitch half the plot, keeping both band edges.
    const bool centered = m_pitchHz > kLowHz && m_pitchHz < kHighHz;
    const double pivot = centered ? m_pitchHz : (kLowHz + kHighHz) / 2.0;
    auto xAt = [&](double hz) {
        const double span = hz < pivot ? pivot - kLowHz : kHighHz - pivot;
        return plot.center().x() + (hz - pivot) * plot.width() / (2 * span);
    };

    const qreal divider = std::round(plot.top() + plot.height() * 0.30);
    const QRectF scope(plot.left(), plot.top(), plot.width(), divider - plot.top());
    const QRectF waterfall(plot.left(), divider, plot.width(), plot.bottom() - divider);
    p.fillRect(plot, QColor::fromRgb(cwPalette::ramp[0]));
    if (m_running && !m_waterfall.isNull()) {
        p.save();
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        // Align the centre of each edge bin with the corresponding frequency tick.
        const double mid = 0.5 + (pivot - kLowHz) / kStepHz;
        const double half = waterfall.width() / 2;
        p.drawImage(QRectF(waterfall.left(), divider, half, waterfall.height()), m_waterfall,
                    QRectF(0.5, 0, mid - 0.5, m_waterfall.height()));
        p.drawImage(QRectF(waterfall.center().x(), divider, half, waterfall.height()), m_waterfall,
                    QRectF(mid, 0, m_waterfall.width() - 0.5 - mid, m_waterfall.height()));
        p.restore();
    }
    p.save();
    p.setRenderHint(QPainter::Antialiasing, false);
    // Only the spectrum has a grid. Leave the waterfall pixels untouched.
    p.setClipRect(scope);
    p.setPen(QPen(QColor(160, 205, 255, 54), 1, Qt::SolidLine));
    const int divisions = std::clamp(int(scope.height() / 15), 3, 10);
    for (int i = 0; i < divisions; ++i) {
        const qreal y = scope.top() + scope.height() * i / divisions;
        p.drawLine(QPointF(scope.left(), y), QPointF(scope.right(), y));
    }
    p.setPen(QPen(QColor(155, 205, 240, 38), 1));
    for (int hz = kLabelStepHz; hz < kHighHz; hz += kLabelStepHz)
        p.drawLine(QPointF(xAt(hz), scope.top()), QPointF(xAt(hz), scope.bottom()));
    p.restore();

    // Reserve room for the pitch label even when a nearby scale mark is close.
    const QString pitchLabel = QString::number(m_pitchHz);
    const double pitchHalf = metrics.horizontalAdvance(pitchLabel) / 2.0;
    if (centered) {
        p.setPen(dim);
        p.drawText(QPointF(plot.center().x() - pitchHalf, box.bottom() - 3), pitchLabel);
    }
    for (int hz = kLowHz + kTickStepHz; hz < kHighHz; hz += kTickStepHz) {
        const double x = std::round(xAt(hz)) + 0.5;
        const bool labelled = hz % kLabelStepHz == 0;
        p.setPen(QPen(line, 1));
        p.drawLine(QPointF(x, plot.bottom()), QPointF(x, plot.bottom() + (labelled ? 4 : 2)));
        if (labelled) {
            p.setPen(dim);
            const QString text = QString::number(hz);
            const double w = metrics.horizontalAdvance(text) / 2.0;
            if ((!centered || std::abs(x - plot.center().x()) > w + pitchHalf + 5)
                && x - w >= plot.left() && x + w <= plot.right())
                p.drawText(QPointF(x - w, box.bottom() - 3), text);
        }
    }
    p.setPen(QPen(line, 1));
    p.drawLine(QPointF(box.left(), std::round(plot.bottom()) + 0.5), QPointF(box.right(), std::round(plot.bottom()) + 0.5));

    if (m_running && m_scaled) {
        const float baseDb = m_floor - kBelowFloorDb;
        const float spanDb = std::max(kMinSpanDb, m_top + kHeadroomDb - baseDb);
        // Keep the cutoff fixed relative to noise even when the widget resizes.
        constexpr float cutoffDb = 8.f;
        const float stepDb = spanDb / divisions;
        const float bottomDb = m_floor + cutoffDb;
        // One solid column per FFT bin, centred on the waterfall sample.
        p.save();
        p.setClipRect(scope);
        p.setRenderHint(QPainter::Antialiasing, false);
        QLinearGradient spectrum(0, divider, 0, scope.top());
        // Start above the background shade to keep low-level bins visible.
        for (int i = 0; i <= 5; ++i)
            spectrum.setColorAt(i / 5.0, QColor::fromRgb(m_tx ? amber(0.55 + i * 0.09, m_txLight)
                                                               : cwPalette::ramp[i + 2]));
        const QBrush bars(spectrum);
        for (int b = 0; b < m_spectrum.bins(); ++b) {
            const double level = std::clamp((m_trace[size_t(b)] - bottomDb) / spanDb, 0.f, 1.f);
            const double hz = m_spectrum.frequency(b);
            if (m_tx && !inTxBand(hz, m_pitchHz)) continue;
            const double left = xAt(hz - kStepHz / 2);
            const double right = xAt(hz + kStepHz / 2);
            const double h = level * scope.height();
            p.fillRect(QRectF(left, divider - h, std::max(1.0, right - left), h), bars);
        }
        p.restore();

        // Relative dB above the tracked noise floor, not calibrated RF power.
        p.save();
        p.setClipRect(scope);
        QFont axis = small;
        axis.setPixelSize(10);
        p.setFont(axis);
        const QFontMetrics fm(axis);
        const qreal spacing = scope.height() / divisions;
        const int stride = spacing >= fm.height() + 1 ? 1 : 2;
        auto label = [&](qreal y, const QString &value) {
            const QRectF tag(scope.left(), y - fm.height() / 2.0,
                             fm.horizontalAdvance(value) + 6, fm.height());
            p.fillRect(tag, QColor(3, 14, 33, 205));
            p.setPen(QColor(188, 220, 244));
            p.drawText(tag, Qt::AlignCenter, value);
        };
        if (scope.height() >= 2 * fm.height()) {
            const qreal bottomLabel = scope.bottom() - fm.height() / 2.0;
            label(bottomLabel, QString::number(qRound(cutoffDb)) + QStringLiteral(" dB"));
            for (int i = 1; i < divisions; i += stride) {
                const qreal y = scope.top() + spacing * i;
                if (y + fm.height() + 1 > bottomLabel) break;
                label(y, QString::number(qRound(cutoffDb + (divisions - i) * stepDb)));
            }
        }
        p.restore();
    }
    const bool note = !(m_running && m_scaled) && !m_message.isEmpty();
    if (note) {
        p.setPen(QColor(200, 225, 250));
        p.setFont(font());
        p.drawText(plot.adjusted(8, 0, -8, 0), Qt::AlignCenter | Qt::TextWordWrap, m_message);
    }

    // The marker ends at the divider to keep the waterfall unobstructed.
    if (!note && m_pitchHz >= kLowHz && m_pitchHz <= kHighHz) {
        const QColor marker = QColor::fromRgb(cwPalette::pitch);
        const double x = xAt(m_pitchHz);
        const double w = std::clamp(scope.width() * 0.023, 5.0, 12.0);
        const double h = std::min(w * 1.9, scope.height() * 0.2);
        p.setPen(QPen(marker, 1.5));
        p.drawLine(QPointF(x, scope.top()), QPointF(x, divider));
        p.setPen(Qt::NoPen);
        p.setBrush(marker);
        p.drawPolygon(QPolygonF({QPointF(x - w, scope.top()), QPointF(x + w, scope.top()),
                                 QPointF(x, scope.top() + h)}));
    }

    if (m_running) {
        p.setFont(small);
        p.setPen(m_tx ? QColor(255, 185, 75) : QColor(109, 207, 240));
        p.drawText(scope.adjusted(0, 1, -5, 0), Qt::AlignTop | Qt::AlignRight,
                   (m_tx ? QStringLiteral("TX ") : QStringLiteral("RX ")) + m_audioStatus);
    }
    // Draw last, outside the spectrum clip, so both edges stay visible.
    if (!note) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(QRectF(plot.left(), divider - 1, plot.width(), 2), QColor(109, 172, 208));
    }
}
