#pragma once

#include "CwWordFormer.h"
#include "DeepCwDecoder.h"

#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSpinBox>
#include <QTextCursor>
#include <QVBoxLayout>

#include <array>
#include <cmath>
#include <complex>
#include <functional>
#include <vector>

namespace ts590 {

// Translate each selected audio tone to baseband, low-pass I and Q, then
// translate to 800 Hz inside the original DeepCW model's training band.
class CwToneFilter {
    using Complex = std::complex<double>;
    Complex inputPhase{1}, outputPhase{1}, inputStep{}, outputStep{};
    std::array<Complex, 6> poles{};
    double alpha = 0;
    int samples = 0;

public:
    void reset(int hz) {
        constexpr double radians = 6.283185307179586 / 48000.0;
        inputStep = std::polar(1.0, -hz * radians);
        outputStep = std::polar(1.0, 800 * radians);
        alpha = 1 - std::exp(-85 * radians);
        poles.fill(Complex{});
        inputPhase = outputPhase = Complex{1};
        samples = 0;
    }

    float next(float sample) {
        Complex value = double(sample) * inputPhase;
        for (auto &pole : poles) {
            pole += alpha * (value - pole);
            value = pole;
        }
        const float result = float(2 * (value * outputPhase).real());
        inputPhase *= inputStep;
        outputPhase *= outputStep;
        if (++samples == 48000) {
            // Both frequencies are integral Hz. Limit phase drift on long runs.
            samples = 0;
            inputPhase = outputPhase = Complex{1};
        }
        return result;
    }
};

class MultiCwPanel final : public QWidget {
    struct Channel {
        QSpinBox *tone = nullptr;
        QPlainTextEdit *view = nullptr;
        QString raw;
        CwToneFilter filter;
        DeepCwDecoder *decoder = nullptr;
        int generation = 0;
    };
    std::array<Channel, 3> channels{};
    std::vector<float> filtered;
    bool running = false;
    bool words = false;

    void render(Channel &c) {
        c.view->setPlainText(words ? formCwWords(c.raw) : c.raw);
        c.view->moveCursor(QTextCursor::End);
        c.view->ensureCursorVisible();
    }

    void retire(Channel &c) {
        ++c.generation;
        if (!c.decoder) return;
        c.decoder->disconnect(this);
        c.decoder->deleteLater();
        c.decoder = nullptr;
    }

    void launch(int i) {
        auto &c = channels[i];
        retire(c);
        c.filter.reset(c.tone->value());
        auto *d = new DeepCwDecoder(this);
        c.decoder = d;
        const int generation = c.generation;
        c.view->setPlaceholderText(tr("Uruchamianie DeepCW…"));
        connect(d, &DeepCwDecoder::ready, this, [this, i, generation] {
            auto &ch = channels[i];
            if (ch.generation == generation)
                ch.view->setPlaceholderText(tr("RX %1 · oczekiwanie na CW").arg(i + 1));
        }, Qt::QueuedConnection);
        connect(d, &DeepCwDecoder::decoded, this, [this, i, generation](const QString &text) {
            auto &ch = channels[i];
            if (ch.generation != generation) return;
            ch.raw = (ch.raw + text).right(4000);
            render(ch);
        }, Qt::QueuedConnection);
        connect(d, &DeepCwDecoder::failed, this, [this, i, generation](const QString &error) {
            auto &ch = channels[i];
            if (ch.generation != generation) return;
            retire(ch);
            ch.view->appendPlainText(error);
            if (!channels[0].decoder && !channels[1].decoder && !channels[2].decoder && failed)
                failed(error);
        }, Qt::QueuedConnection);
        d->start();
    }

public:
    std::function<void(const QString &)> failed;
    explicit MultiCwPanel(const QFont &font, QWidget *parent = nullptr) : QWidget(parent) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(3);
        constexpr int defaults[] = {500, 750, 950};
        for (int i = 0; i < 3; ++i) {
            auto &c = channels[i];
            auto *row = new QHBoxLayout;
            c.tone = new QSpinBox;
            c.tone->setRange(100, 1000);
            c.tone->setSingleStep(5);
            c.tone->setKeyboardTracking(false);
            c.tone->setSuffix(" Hz");
            c.tone->setToolTip(tr("Ton audio RX %1. Zmiana czyści tylko ten kanał.").arg(i + 1));
            const QString key = QStringLiteral("cw/multiTone%1").arg(i);
            c.tone->setValue(QSettings().value(key, defaults[i]).toInt());
            c.view = new QPlainTextEdit;
            c.view->setReadOnly(true);
            c.view->setFont(font);
            c.view->setMinimumHeight(34);
            c.view->setPlaceholderText(tr("RX %1").arg(i + 1));
            row->addWidget(c.tone);
            row->addWidget(c.view, 1);
            layout->addLayout(row, 1);
            connect(c.tone, &QSpinBox::valueChanged, this, [this, i, key](int hz) {
                QSettings().setValue(key, hz);
                channels[i].raw.clear();
                channels[i].view->clear();
                if (running) launch(i);
            });
        }
    }

    bool active() const { return running; }
    void start() {
        if (running) return;
        running = true;
        for (int i = 0; i < 3; ++i) launch(i);
    }
    void stop() {
        running = false;
        for (auto &c : channels) {
            retire(c);
            c.view->setPlaceholderText(tr("Odbiór zatrzymany"));
        }
    }
    void setWords(bool on) {
        words = on;
        for (auto &c : channels) render(c);
    }
    void clearText() {
        for (auto &c : channels) {
            c.raw.clear();
            c.view->clear();
        }
    }
    void push(const float *data, qsizetype count) {
        filtered.resize(size_t(count));
        for (auto &c : channels) {
            if (!c.decoder) continue;
            for (qsizetype j = 0; j < count; ++j)
                filtered[size_t(j)] = c.filter.next(data[j]);
            c.decoder->push(filtered.data(), count);
        }
    }
};

} // namespace ts590
