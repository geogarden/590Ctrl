#pragma once

#include "CwWordFormer.h"
#include "DeepCwDecoder.h"

#include <QDir>
#include <QFileInfo>
#include <QLabel>
#include <QProcess>
#include <QProcessEnvironment>
#include <QtEndian>
#include <QHBoxLayout>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSpinBox>
#include <QTextCursor>
#include <QVBoxLayout>

#include <algorithm>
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

    void tune(double hz) {
        inputStep = std::polar(1.0, -hz * 6.283185307179586 / 48000.0);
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
            // Keep phase continuous across tuning changes.
            samples = 0;
            inputPhase /= std::abs(inputPhase);
            outputPhase = Complex{1};
        }
        return result;
    }
};

// Search a 100 ms window near the radio pitch. Freeze on silence/noise.
class CwTracker {
    CwToneFilter filter;
    std::array<float, 4800> block{};
    int used = 0;
    int center = 0;
    double hz = 0;
public:
    void reset(int pitch) {
        center = pitch;
        hz = pitch;
        used = 0;
        filter.reset(pitch);
    }
    double frequency() const { return hz; }
    float next(float x, int pitch) {
        if (pitch != center) reset(pitch);
        block[used++] = x;
        if (used == int(block.size())) {
            used = 0;
            double energy = 0, best = 0;
            int peak = center;
            for (double v : block) energy += v * v;
            for (int f = center - 35; f <= center + 35; f += 5) {
                const double coeff = 2 * std::cos(6.283185307179586 * f / 48000);
                double a = 0, b = 0;
                for (double v : block) {
                    const double y = v + coeff * a - b;
                    b = a;
                    a = y;
                }
                const double power = a*a + b*b - coeff*a*b;
                if (power > best) { best = power; peak = f; }
            }
            if (energy > 1e-10 && best > 12 * energy) {
                hz += 0.6 * (peak - hz);
                filter.tune(hz);
            }
        }
        return filter.next(x);
    }
};

// Estimate receive speed before CWformer's buffered text output.
// At 48 kHz, 120 samples span two cycles of the translated 800 Hz tone.
class CwRxSpeed {
    std::array<int, 20> marks{};
    int pos = 0, size = 0, samples = 0, duration = 0, idle = 0;
    double energy = 0, peak = 0;
    bool down = false;
    int speed = 0;

    int estimate() const {
        if (size < 6) return 0;
        double best = 0;
        int result = 0;
        for (int wpm = 6; wpm <= 60; ++wpm) {
            // Standard PARIS timing: dot = 1200 / WPM milliseconds.
            const double dot = 480.0 / wpm;
            int dots = 0, dashes = 0;
            double score = 0;
            for (int i = 0; i < size; ++i) {
                const double units = marks[i] / dot;
                const bool dash = units > 1.8;
                const double error = std::abs(units / (dash ? 3.0 : 1.0) - 1);
                if (error > 0.25) continue;
                if (dash) ++dashes;
                else ++dots;
                score += 1 - error * error * 16;
            }
            if (dots && dashes && score >= size * 0.65 && score > best) {
                best = score;
                result = wpm;
            }
        }
        return result;
    }
public:
    int wpm() const { return speed; }
    void add(float x) {
        energy += double(x) * x;
        if (++samples < 120) return;
        samples = 0;
        const double power = energy / 120;
        energy = 0;
        peak = std::max(power, peak * 0.998);
        const bool on = power > std::max(1e-11, peak * (down ? 0.16 : 0.36));
        if (++idle >= 1600) {
            size = pos = speed = idle = 0;
        }
        if (on != down) {
            if (down && duration >= 6 && duration <= 260) {
                marks[pos] = duration;
                pos = (pos + 1) % int(marks.size());
                size = std::min(size + 1, int(marks.size()));
                idle = 0;
                speed = estimate();
            }
            down = on;
            duration = 0;
        }
        if (duration < 261) ++duration;
    }
};

class MultiCwPanel final : public QWidget {
    struct Channel {
        CwRxSpeed meter;
        QString prefix;
        int last = -1;
        QLabel *label = nullptr;
        QSpinBox *tone = nullptr;
        QPlainTextEdit *view = nullptr;
        QString raw;
        CwToneFilter filter;
        DeepCwDecoder *decoder = nullptr;
        int generation = 0;
    };
    std::array<Channel, 3> channels{};
    std::vector<float> filtered;
    int mode = 0;
    CwTracker tracker;
    QProcess *field = nullptr;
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

    CwRxSpeed rxSpeed;
    int rxPitch = 0;
    static QString speedText(int wpm) {
        return wpm ? tr("≈%1 WPM").arg(wpm) : tr("— WPM");
    }
    void showSpeed(Channel &c, int wpm) {
        if (c.last == wpm) return;
        c.last = wpm;
        c.label->setText(c.prefix + speedText(wpm));
    }
    void stopField() {
        if (!field) return;
        auto *proc = field;
        field = nullptr;
        proc->disconnect(this);
        if (proc->state() != QProcess::NotRunning) proc->kill();
        proc->deleteLater();
    }

    void fieldError(const QString &message) {
        stopField();
        channels[2].view->appendPlainText(message);
        if (!channels[0].decoder && !channels[1].decoder && failed) failed(message);
    }

    void startField() {
        const QString root = QDir::homePath() + QStringLiteral("/.local/share/590ctrl/decoders/cwformer");
        const QString python = root + QStringLiteral("/venv/bin/python");
        if (!QFileInfo::exists(python) || !QFileInfo::exists(root + QStringLiteral("/cwformer-field-greedy.pt"))) {
            fieldError(tr("Brak CWformer. Uruchom bash scripts/install-cw-decoders.sh cwformer"));
            return;
        }
        field = new QProcess(this);
        field->setWorkingDirectory(root);
        auto env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("OMP_NUM_THREADS"), QStringLiteral("2"));
        field->setProcessEnvironment(env);
        channels[2].view->setPlaceholderText(tr("CWformer · oczekiwanie na CW…"));
        connect(field, &QProcess::readyReadStandardOutput, this, [this] {
            auto &ch = channels[2];
            ch.raw = (ch.raw + QString::fromUtf8(field->readAllStandardOutput())).right(4000);
            render(ch);
        });
        connect(field, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
            if (error == QProcess::FailedToStart) fieldError(field->errorString());
        });
        connect(field, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
            fieldError(tr("CWformer zakończył pracę. ") + QString::fromUtf8(field->readAllStandardError().right(500)));
        });
        field->start(python, {QStringLiteral("-u"), QStringLiteral("-m"), QStringLiteral("neural_decoder.greedy_receiver"),
                              QStringLiteral("cwformer-field-greedy.pt"), QStringLiteral("--stdin-rate"), QStringLiteral("48000")});
    }

    void launch(int i) {
        auto &c = channels[i];
        retire(c);
        c.meter = {};
        showSpeed(c, 0);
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
            if (!channels[0].decoder && !channels[1].decoder && !channels[2].decoder && !field && failed)
                failed(error);
        }, Qt::QueuedConnection);
        d->start(mode != 0 && i == 1);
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
            c.label = new QLabel;
            c.label->hide();
            row->addWidget(c.label);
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

    QLabel *singleSpeed = new QLabel(speedText(0), this);
    void resetSingle() {
        rxPitch = 0;
        rxSpeed = {};
        singleSpeed->setText(speedText(0));
    }
    void measureSingle(const float *data, qsizetype count, int pitch) {
        if (rxPitch != pitch) {
            rxPitch = pitch;
            tracker.reset(pitch);
            rxSpeed = {};
        }
        for (qsizetype j = 0; j < count; ++j)
            rxSpeed.add(tracker.next(data[j], pitch));
        singleSpeed->setText(speedText(rxSpeed.wpm()));
    }

    QPlainTextEdit *rxView(int i) const { return channels[i].view; }
    QString rxSpeedText(int i) const { return speedText(channels[i].last); }
    QString rxSource(int i) const {
        return mode ? channels[i].prefix.section(QStringLiteral(" · "), 0, 0)
                    : channels[i].tone->text();
    }
    bool showsChannel(int i) const { return !mode || mode == 3 || mode == i; }
    int engine() const { return mode; }
    void setEngine(int index) {
        mode = index;
        rxSpeed = {};
        clearText();
        const QStringList names{tr("DeepCW"), tr("Narrow"), tr("CWformer")};
        for (int i = 0; i < 3; ++i) {
            auto &c = channels[i];
            c.prefix = mode ? names[i] + QStringLiteral(" · ") : QString();
            c.last = -1;
            showSpeed(c, 0);
            c.label->setToolTip(tr("Tempo odbioru z długości kropek i kresek"));
            c.label->setVisible(showsChannel(i));
            c.tone->setVisible(!mode);
            c.view->setVisible(showsChannel(i));
            static_cast<QVBoxLayout *>(layout())->setStretch(i, (!mode || mode == 3 || mode == i) ? 1 : 0);
        }
    }

    bool active() const { return running; }
    void start() {
        if (running) return;
        running = true;
        if (!mode) {
            for (int i = 0; i < 3; ++i) launch(i);
            return;
        }
        rxSpeed = {};
        tracker.reset(0);
        if (mode == 3) launch(0);
        if (mode != 2) launch(1);
        if (mode != 1) startField();
    }
    void stop() {
        running = false;
        stopField();
        for (auto &c : channels) {
            retire(c);
            showSpeed(c, 0);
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
    void push(const float *data, qsizetype count, int pitch) {
        filtered.resize(size_t(count));
        if (mode) {
            for (qsizetype j = 0; j < count; ++j)
                filtered[size_t(j)] = tracker.next(data[j], pitch);
            for (auto &c : channels)
                if (c.decoder) c.decoder->push(filtered.data(), count);
            if (rxPitch != pitch) {
                rxPitch = pitch;
                rxSpeed = {};
            }
            for (float sample : filtered) rxSpeed.add(sample);
            for (auto &c : channels) showSpeed(c, rxSpeed.wpm());
            if (field) {
                if (field->bytesToWrite() > 12 * 48000 * 2) {
                    fieldError(tr("CWformer nie nadąża z odbiorem audio."));
                    return;
                }
                QByteArray pcm(count * 2, Qt::Uninitialized);
                for (qsizetype j = 0; j < count; ++j)
                    qToLittleEndian<qint16>(qint16(qBound(-1.f, filtered[size_t(j)], 1.f) * 32767), pcm.data() + j*2);
                if (field->write(pcm) < 0) fieldError(tr("Błąd przesyłania audio CWformer."));
            }
            return;
        }
        for (auto &c : channels) {
            if (!c.decoder) continue;
            for (qsizetype j = 0; j < count; ++j)
                filtered[size_t(j)] = c.filter.next(data[j]);
            c.decoder->push(filtered.data(), count);
            for (float sample : filtered) c.meter.add(sample);
            showSpeed(c, c.meter.wpm());
        }
    }
};

} // namespace ts590
