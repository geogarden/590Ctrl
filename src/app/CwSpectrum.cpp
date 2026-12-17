#include "CwSpectrum.h"

#include <QPainter>
#include <QPolygonF>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr double kStepHz = 5;
constexpr float kFallDb = 5.f;        // a frame, 25 frames a second
constexpr float kMinSpanDb = 36;       // noise stays low in the display until a signal stands this far above it
constexpr float kBelowFloorDb = 4;
constexpr float kHeadroomDb = 3;
constexpr float kQuietestFloorDb = -100;
constexpr int kLabelStepHz = 400;
constexpr int kTickStepHz = 100;

QRgb signalColor(float db)
{
    // Relative to the local noise floor, so strong stations do not wash out weak traces.
    static constexpr int stops[][3] = {
        {0, 0, 0}, {16, 0, 2}, {52, 1, 5}, {99, 3, 13},
        {160, 9, 29}, {167, 40, 100}, {108, 108, 244}, {199, 205, 255}, {255, 255, 255}
    };
    const float t = std::clamp((db + 6.f) / 5.f, 0.f, 8.f);
    const int i = std::min(int(t), 7);
    auto channel = [&](int n) {
        return int(stops[i][n] + (stops[i + 1][n] - stops[i][n]) * (t - i));
    };
    return qRgb(channel(0), channel(1), channel(2));
}


}   // namespace

CwSpectrum::CwSpectrum(QWidget *parent)
    : QWidget(parent), m_spectrum(kLowHz, kHighHz, kStepHz), m_trace(size_t(m_spectrum.bins()), 0.f)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    setToolTip(tr("The audio being received, %1 to %2 Hz. The red line is the CW pitch: tune until the signal's "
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

void CwSpectrum::setPitchHz(int hz)
{
    if (hz == m_pitchHz)
        return;
    m_pitchHz = hz;
    update();
}

void CwSpectrum::start()
{
    m_message.clear();
    if (!m_running) {
        m_running = true;
        m_scaled = false;
        m_spectrum.reset();
        m_waterfall = QImage(m_spectrum.bins(), 200, QImage::Format_RGB32);
        m_waterfall.fill(qRgb(0, 0, 0));
    }
    update();
}

void CwSpectrum::stop(const QString &message)
{
    m_running = false;
    m_message = message;
    update();
}

void CwSpectrum::addSamples(const float *samples, qsizetype count)
{
    if (!m_running || !m_spectrum.push(samples, count))
        return;
    const std::vector<float> &levels = m_spectrum.levels();

    // The noise level: most of the band is noise, a signal only a few steps.
    std::vector<float> sorted = levels;
    const auto middle = sorted.begin() + qsizetype(sorted.size()) * 7 / 10;
    std::nth_element(sorted.begin(), middle, sorted.end());
    const float floor = std::max(*middle, kQuietestFloorDb);
    const float peak = *std::max_element(levels.begin(), levels.end());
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
        std::memmove(bits + stride, bits, size_t(stride * (m_waterfall.height() - 1)));
        auto *row = reinterpret_cast<QRgb *>(bits);
        for (int i = 0; i < m_waterfall.width(); ++i)
            row[i] = signalColor(levels[size_t(i)] - m_floor);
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
    const QColor accent(187, 190, 245);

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
    p.fillRect(plot, Qt::black);
    if (m_running && m_scaled && !m_waterfall.isNull()) {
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
    p.setPen(QPen(QColor(185, 185, 190, 118), 1, Qt::SolidLine));
    const int divisions = std::clamp(int(scope.height() / 15), 3, 10);
    for (int i = 0; i < divisions; ++i) {
        const qreal y = scope.top() + scope.height() * i / divisions;
        p.drawLine(QPointF(scope.left(), y), QPointF(scope.right(), y));
    }
    p.setPen(QPen(QColor(175, 175, 180, 62), 1));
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
        const float bottomDb = m_floor - kBelowFloorDb;
        const float spanDb = std::max(kMinSpanDb, m_top + kHeadroomDb - bottomDb);
        // One solid column per FFT bin, centred on the waterfall sample.
        p.save();
        p.setClipRect(scope);
        p.setRenderHint(QPainter::Antialiasing, false);
        for (int b = 0; b < m_spectrum.bins(); ++b) {
            const double level = std::clamp((m_trace[size_t(b)] - bottomDb) / spanDb, 0.f, 1.f);
            const double hz = m_spectrum.frequency(b);
            const double left = xAt(hz - kStepHz / 2);
            const double right = xAt(hz + kStepHz / 2);
            const double h = level * scope.height();
            p.fillRect(QRectF(left, divider - h, std::max(1.0, right - left), h), accent);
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
        const QColor red(248, 8, 8);
        const double x = xAt(m_pitchHz);
        const double w = std::clamp(scope.width() * 0.023, 5.0, 12.0);
        const double h = std::min(w * 1.9, scope.height() * 0.2);
        p.setPen(QPen(red, 1.5));
        p.drawLine(QPointF(x, scope.top()), QPointF(x, divider));
        p.setPen(Qt::NoPen);
        p.setBrush(red);
        p.drawPolygon(QPolygonF({QPointF(x - w, scope.top()), QPointF(x + w, scope.top()),
                                 QPointF(x, scope.top() + h)}));
    }

    // Draw last, outside the spectrum clip, so both edges stay visible.
    if (!note) {
        p.setRenderHint(QPainter::Antialiasing, false);
        p.fillRect(QRectF(plot.left(), divider - 1, plot.width(), 2), QColor(198, 198, 201));
    }
}
