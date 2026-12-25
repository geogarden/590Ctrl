#pragma once

#include <QComboBox>
#include <QDir>
#include <QFileInfo>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSerialPort>
#include <QSerialPortInfo>
#include <QSettings>
#include <QTimer>
#include <functional>
#include <utility>
#include <string>

// One explicitly opened WinKey session. Never replay text after reconnect.
class WinKeyPanel final : public QWidget {
    enum Phase { Closed, Boot, Version, Echo, Ready };
    Phase phase = Closed;
    QSerialPort serial;
    QTimer clock;
    QComboBox *route = new QComboBox(this);
    QComboBox *ports = new QComboBox(this);
    QPushButton *scan = new QPushButton(tr("Odśwież"), this);
    QPushButton *link = new QPushButton(tr("Połącz"), this);
    QLabel *state = new QLabel(this);
    QByteArray queue;
    int wait = 0, version = 0, silence = 0;
    bool paused = false, sending = false, closing = false;
    QString cat;
    bool allowed = false;
    std::function<void()> changed;

    static QString identity(QString name) {
#ifdef Q_OS_UNIX
        if (!name.isEmpty() && !name.startsWith('/')) name.prepend("/dev/");
        return QFileInfo(name).canonicalFilePath();
#else
        return name.toUpper();
#endif
    }

    void refresh() {
        const QString saved = ports->currentText().trimmed();
        ports->clear();
        const QDir ids("/dev/serial/by-id");
        if (ids.exists())
            for (const QString &id : ids.entryList(QDir::Files | QDir::System | QDir::NoDotAndDotDot))
                ports->addItem(ids.absoluteFilePath(id));
        for (const auto &info : QSerialPortInfo::availablePorts()) {
#ifdef Q_OS_WIN
            ports->addItem(info.portName());
#else
            ports->addItem(info.systemLocation());
#endif
        }
        ports->setCurrentIndex(-1);
        ports->setEditText(saved);
        ports->lineEdit()->setCursorPosition(0);
    }

    void display(const QString &message) {
        state->setText(message);
        state->setToolTip(message);
        const bool open = phase != Closed;
        ports->setEnabled(!open);
        scan->setEnabled(!open);
        link->setText(open ? tr("Rozłącz") : tr("Połącz"));
        link->setEnabled(open || allowed);
    }

    bool writeBytes(const QByteArray &bytes) {
        if (serial.write(bytes) == bytes.size()) return true;
        closeSession(tr("Błąd zapisu USB"));
        return false;
    }

    void begin() {
        const QString path = ports->currentText().trimmed();
        const QString id = identity(path);
        if (!allowed || id.isEmpty() || identity(cat).isEmpty() || id == identity(cat)) {
            display(tr("Wybierz inny port niż CAT"));
            return;
        }
#ifdef Q_OS_LINUX
        if (!id.startsWith("/dev/ttyUSB") && !id.startsWith("/dev/ttyACM")) {
            display(tr("Wybierz port USB"));
            return;
        }
#endif
        serial.setPortName(id);
        serial.setBaudRate(1200);
        serial.setDataBits(QSerialPort::Data8);
        serial.setParity(QSerialPort::NoParity);
        serial.setStopBits(QSerialPort::TwoStop);
        serial.setFlowControl(QSerialPort::NoFlowControl);
        if (!serial.open(QIODevice::ReadWrite)) {
            display(tr("Błąd portu"));
            state->setToolTip(serial.errorString());
            return;
        }
        phase = Boot;
        wait = 60; // Allow USB reset on Arduino Mega.
        display(tr("Uruchamianie…"));
        clock.start(40);
    }

    void tick() {
        if (phase == Closed) return;
        if (phase != Ready) {
            if (--wait > 0) return;
            if (phase != Boot) {
                closeSession(tr("Brak odpowiedzi WK"));
                return;
            }
            serial.readAll();
            phase = Version;
            wait = 50;
            writeBytes(QByteArray::fromHex("0002"));
            return;
        }
        if (!sending && !paused && queue.isEmpty()) return;
        if (++silence > 125) {
            closeSession(tr("Utracono odpowiedź WK"));
            return;
        }
        if (silence % 25 == 0 && !writeBytes(QByteArray::fromHex("15"))) return;
        if (paused || queue.isEmpty() || serial.bytesToWrite() > 0) return;
        const int n = queue.at(0) == 0x1b ? 3 : 1;
        const QByteArray chunk = queue.left(n);
        queue.remove(0, n);
        sending = true;
        writeBytes(chunk);
    }

    void receive() {
        const auto bytes = serial.readAll();
        for (unsigned char b : bytes) {
            if (phase == Version && b >= 10 && b <= 39) {
                version = b;
                phase = Echo;
                wait = 50;
                if (!writeBytes(QByteArray::fromHex("000455"))) return;
            } else if (phase == Echo && b == 0x55) {
                phase = Ready;
                QSettings().setValue("cw/wkPort", ports->currentText().trimmed());
                display(tr("WK v%1").arg(version));
                changed();
            } else if (phase == Ready && (b & 0xc0) == 0xc0) {
                silence = 0;
                paused = b & 1;
                sending = b & 4;
                if (b & 2) queue.clear();
                display(sending || !queue.isEmpty() ? tr("Nadawanie…") : tr("WK v%1").arg(version));
            }
        }
    }

public:
    explicit WinKeyPanel(std::function<void()> updateUi) : changed(std::move(updateUi)) {
        auto *row = new QGridLayout(this);
        row->setContentsMargins(0, 0, 0, 0);
        route->addItems({tr("CAT"), tr("WinKeyer USB")});
        ports->setEditable(true);
        ports->setInsertPolicy(QComboBox::NoInsert);
        ports->setMinimumContentsLength(12);
        ports->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        ports->lineEdit()->setPlaceholderText(tr("Port WinKeyera"));
        ports->setToolTip(tr("Osobny port USB keyera, np. /dev/serial/by-id/… lub /dev/winkeyer"));
        ports->setEditText(QSettings().value("cw/wkPort").toString());
        route->setToolTip(tr("Sposób wysyłania tekstu i makr CW. Radio nadal korzysta z osobnego portu CAT."));
        row->setHorizontalSpacing(8);
        row->setVerticalSpacing(4);
        row->setColumnStretch(1, 1);
        row->addWidget(new QLabel(tr("CW TX")), 0, 0);
        row->addWidget(route, 0, 1, 1, 2);
        row->addWidget(ports, 1, 0, 1, 2);
        row->addWidget(scan, 1, 2);
        row->addWidget(state, 2, 0, 1, 2);
        row->addWidget(link, 2, 2);
        state->setMaximumWidth(185);
        state->setMinimumWidth(75);
        state->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        auto select = [this] {
            for (QWidget *w : QList<QWidget *>{ports, scan, link, state}) w->setVisible(selected());
            if (selected()) refresh();
            display(tr("Rozłączony"));
        };
        route->setCurrentIndex(QSettings().value("cw/useWinKey", false).toBool() ? 1 : 0);
        select();
        connect(route, &QComboBox::currentIndexChanged, this, [this, select] {
            closeSession();
            QSettings().setValue("cw/useWinKey", selected());
            select();
            changed();
        });
        connect(scan, &QPushButton::clicked, this, [this]{ refresh(); });
        connect(link, &QPushButton::clicked, this, [this] {
            if (phase == Closed) begin();
            else closeSession();
        });
        connect(&clock, &QTimer::timeout, this, [this]{ tick(); });
        connect(&serial, &QSerialPort::readyRead, this, [this]{ receive(); });
        connect(&serial, &QSerialPort::errorOccurred, this, [this](QSerialPort::SerialPortError err) {
            if (!closing && phase != Closed && (err == QSerialPort::ResourceError ||
                err == QSerialPort::WriteError || err == QSerialPort::ReadError ||
                err == QSerialPort::DeviceNotFoundError)) closeSession(tr("Błąd USB"));
        }, Qt::QueuedConnection);
    }

    bool selected() const { return route->currentIndex() == 1; }
    bool ready() const { return phase == Ready; }
    void radioState(bool cw, const QString &device, bool catBusy) {
        cat = device;
        allowed = cw && !cat.isEmpty() && !catBusy;
        route->setEnabled(!catBusy);
        link->setEnabled(allowed || phase != Closed);
        if (!allowed && phase != Closed) closeSession();
    }

    void abortTx() {
        queue.clear();
        paused = sending = false;
        silence = 0;
        if (ready() && writeBytes(QByteArray::fromHex("0a"))) display(tr("WK v%1").arg(version));
    }
    void closeSession(const QString &message = QStringLiteral("Rozłączony")) {
        if (closing || phase == Closed) return;
        closing = true;
        clock.stop();
        const bool opened = phase == Ready || phase == Echo;
        phase = Closed;
        abortTx();
        if (serial.isOpen()) {
            if (opened) {
                serial.write(QByteArray::fromHex("0a0003"));
                serial.waitForBytesWritten(100);
            }
            serial.close();
        }
        display(message);
        closing = false;
        changed();
    }

    static std::string encode(const std::string &text) {
        const std::string shortcuts("[]<>_\\#%");
        const std::string pairs("BTKNASSKARBKHHSN");
        const std::string alphabet(" ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.,/?=:+-'\"()@!");
        std::string result;
        for (char c : text) {
            const auto idx = shortcuts.find(c);
            if (idx != std::string::npos) {
                result += char(0x1b);
                result += pairs.substr(idx * 2, 2);
            } else if (alphabet.find(c) != std::string::npos) {
                result += c;
            } else return {};
        }
        return result;
    }

    bool enqueue(const QString &text, int wpm) {
        if (!ready() || !allowed) return false;
        if (text.contains(QStringLiteral("[CALL]"), Qt::CaseInsensitive)) return false;
        const QByteArray payload = QByteArray::fromStdString(encode(text.toUpper().simplified().toStdString()));
        if (payload.isEmpty()) {
            display(tr("Nieobsługiwany tekst CW"));
            return false;
        }
        if (payload.size() + queue.size() + (queue.isEmpty() ? 0 : 1) > 2048) {
            display(tr("Limit 2048 bajtów"));
            return false;
        }
        QByteArray speed(1, char(2));
        speed.append(char(qBound(5, wpm, 60)));
        if (!writeBytes(speed)) return false;
        if (!queue.isEmpty()) queue.append(' ');
        queue.append(payload);
        silence = 0;
        display(tr("Nadawanie…"));
        return true;
    }
};
