#pragma once
#include "Radio.h"
#include <QAbstractButton>
#include <QHostAddress>
#include <QNetworkRequest>
#include <QUrl>
#include <QCheckBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketCorsAuthenticator>
#include <QWebSocketServer>
#include <functional>

namespace ts590 {

// Uses the existing CAT session. Only the authenticated HTTP client ever sees the key.
class WavelogBridge final : public QObject {
    Radio &radio;
    std::function<bool()> simulator;
    QNetworkAccessManager network;
    QPointer<QNetworkReply> pending;
    QTcpServer http;
    QWebSocketServer ws{"590Ctrl", QWebSocketServer::NonSecureMode};
    QList<QWebSocket *> clients;
    QTimer clock;
    QPointer<QLabel> indicator;
    QUrl endpoint;
    QString name, key, origin, status, warnings;
    bool enabled = false, qsy = false, changeMode = false;
    QJsonObject previous, lastPosted;
    qint64 nextPost = 0, refresh = 0;
    int generation = 0;

    static QUrl api(QString text) {
        QUrl u(text.trimmed(), QUrl::StrictMode);
        if (!u.isValid() || u.host().isEmpty() || !u.userInfo().isEmpty() ||
            u.hasQuery() || u.hasFragment() || (u.scheme() != "https" && u.scheme() != "http"))
            return {};
        QString path = u.path();
        while (path.endsWith('/')) path.chop(1);
        if (!path.endsWith("/api/radio")) {
            if (!path.endsWith("/index.php")) path += "/index.php";
            path += "/api/radio";
        }
        u.setPath(path);
        return u;
    }

    void report(const QString &message) {
        status = message + warnings;
        if (indicator) indicator->setText(status);
    }

    bool ready() const {
        return enabled && radio.state() == Radio::State::Connected && !simulator()
            && radio.rxVfo() != Vfo::Memory && radio.txVfo() != Vfo::Memory;
    }

    QString mode() const {
        switch (radio.mode()) {
        case Mode::CW: case Mode::CWR: return "CW";
        case Mode::FSK: case Mode::FSKR: return "RTTY";
        case Mode::LSB: return radio.dataMode() ? "PKTLSB" : "LSB";
        case Mode::USB: return radio.dataMode() ? "PKTUSB" : "USB";
        case Mode::AM: return "AM";
        case Mode::FM: return radio.dataMode() ? "PKTFM" : "FM";
        default: return {};
        }
    }

    static QString json(const QJsonObject &obj) {
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
    }

    void tick() {
        const auto now = QDateTime::currentMSecsSinceEpoch();
        const auto tx = radio.frequency(radio.txVfo());
        const auto rx = radio.frequency(radio.rxVfo());
        if (!ready() || tx <= 0 || rx <= 0 || mode().isEmpty()) {
            previous = lastPosted = QJsonObject{};
            report(enabled ? "Oczekiwanie na radio (symulator pomijany)" : "Wyłączono");
            return;
        }
        QJsonObject data{{"radio", name}, {"frequency", tx}, {"mode", mode()}};
        if (radio.split()) data["frequency_rx"] = rx;
        if (auto watts = radio.txPower()) data["power"] = *watts;
        if (http.isListening()) data["cat_url"] = "http://127.0.0.1:54321";
        if (previous != data || now >= refresh) {
            previous = data;
            refresh = now + 5000;
            auto live = data;
            live["type"] = "radio_status";
            live["timestamp"] = now;
            for (auto *client : clients) client->sendTextMessage(json(live));
        }
        if (pending || now < nextPost || (lastPosted == data && now < nextPost + 4000)) return;
        nextPost = now + 1000;
        QNetworkRequest req(endpoint);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setTransferTimeout(8000);
        auto payload = data;
        payload["key"] = key;
        auto *reply = network.post(req, json(payload).toUtf8());
        pending = reply;
        connect(reply, &QNetworkReply::finished, this, [this, reply, data, epoch = generation] {
            reply->deleteLater();
            if (epoch != generation) return;
            pending.clear();
            if (!ready()) return;
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto response = QJsonDocument::fromJson(reply->readAll()).object();
            if (reply->error() == QNetworkReply::NoError && code == 200 && response["status"].toString() == "success") {
                lastPosted = data;
                report("Wavelog OK · " + QTime::currentTime().toString("HH:mm:ss"));
            } else {
                nextPost = QDateTime::currentMSecsSinceEpoch() + (code == 429 ? 60000 : 15000);
                report(code == 401 || code == 403 ? "Sprawdź klucz API i uprawnienia zapisu" :
                       code ? QString("Błąd API (HTTP %1) · sprawdź adres").arg(code) : "Błąd połączenia lub TLS");
            }
        });
    }

    bool tune(const QByteArray &path) {
        if (!ready() || radio.transmitting() || !qsy || radio.split()) return false;
        static const QRegularExpression route(R"(^/([0-9]{5,8})(?:/([A-Za-z0-9+-]{1,12}))?/?$)");
        const auto match = route.match(QString::fromLatin1(path));
        if (!match.hasMatch()) return false;
        const auto hz = match.captured(1).toLongLong();
        if (hz < kMinFrequencyHz || hz > kMaxFrequencyHz) return false;
        const auto m = match.captured(2).toUpper();
        radio.setFrequency(radio.rxVfo(), hz);
        if (changeMode) {
            if (m == "CW") radio.setMode(Mode::CW, false);
            else if (m == "USB") radio.setMode(Mode::USB, false);
            else if (m == "LSB") radio.setMode(Mode::LSB, false);
            else if (m == "SSB") radio.setMode(hz < 8000000 ? Mode::LSB : Mode::USB, false);
            else if (m == "FM") radio.setMode(Mode::FM, false);
            else if (m == "AM") radio.setMode(Mode::AM, false);
            else if (m == "RTTY") radio.setMode(Mode::FSK, false);
            else if (m == "FT8" || m == "FT4" || m == "DIGI" || m == "PKTUSB") radio.setMode(Mode::USB, true);
        }
        return true;
    }

    void acceptHttp() {
        while (auto *s = http.nextPendingConnection()) {
            s->setReadBufferSize(8192);
            QTimer::singleShot(3000, s, &QTcpSocket::abort);
            connect(s, &QTcpSocket::disconnected, s, &QObject::deleteLater);
            connect(s, &QTcpSocket::readyRead, this, [this, s, epoch = generation] {
                const auto raw = s->peek(8192);
                const auto end = raw.indexOf("\r\n\r\n");
                if (end < 0 || s->property("done").toBool()) return;
                s->setProperty("done", true);
                const auto lines = raw.left(end).split('\n');
                const auto first = lines.first().trimmed().split(' ');
                QList<QByteArray> origins, hosts;
                for (const auto &line : lines) {
                    const auto i = line.indexOf(':');
                    if (i <= 0) continue;
                    const auto field = line.left(i).toLower();
                    if (field == "origin") origins << line.mid(i+1).trimmed();
                    if (field == "host") hosts << line.mid(i+1).trimmed().toLower();
                }
                const bool allowed = epoch == generation && origins.size() == 1 && origins.first() == origin.toUtf8()
                    && hosts.size() == 1 && (hosts.first() == "127.0.0.1:54321" || hosts.first() == "localhost:54321");
                const bool ok = allowed && first.size() == 3 && (first[0] == "OPTIONS" ||
                    (first[0] == "GET" && tune(first[1].split('?').first())));
                QByteArray out = ok ? "HTTP/1.1 200 OK\r\n" : "HTTP/1.1 403 Forbidden\r\n";
                if (allowed) out += "Access-Control-Allow-Origin: " + origin.toUtf8() +
                    "\r\nAccess-Control-Allow-Methods: GET, OPTIONS\r\nAccess-Control-Allow-Private-Network: true\r\n";
                s->write(out + "Connection: close\r\nContent-Length: 2\r\n\r\n" + (ok ? "OK" : "NO"));
                s->disconnectFromHost();
            });
        }
    }

    void configure() {
        ++generation;
        clock.stop();
        if (pending) pending->abort();
        pending.clear();
        http.close();
        ws.close();
        const auto old = clients;
        clients.clear();
        for (auto *c : old) c->close();
        lastPosted = previous = QJsonObject{};
        nextPost = refresh = 0;
        warnings.clear();
        QSettings prefs;
        prefs.beginGroup("wavelog");
        endpoint = api(prefs.value("url").toString());
        QUrl base = endpoint.adjusted(QUrl::RemovePath);
        if ((base.scheme() == "https" && base.port() == 443) ||
            (base.scheme() == "http" && base.port() == 80)) base.setPort(-1);
        origin = QString::fromLatin1(base.toEncoded());
        key = prefs.value("key").toString();
        name = prefs.value("name", "590Ctrl").toString();
        enabled = prefs.value("enabled", false).toBool() && endpoint.isValid() && !key.isEmpty() && !name.isEmpty();
        qsy = enabled && prefs.value("qsy", false).toBool();
        changeMode = prefs.value("mode", false).toBool();
        if (qsy && !http.listen(QHostAddress::LocalHost, 54321)) warnings += "\nPort QSY 54321 niedostępny";
        if (enabled && prefs.value("ws", true).toBool() && !ws.listen(QHostAddress::LocalHost, 54322))
            warnings += "\nPort WebSocket 54322 niedostępny";
        report(enabled ? "Łączenie…" : "Wyłączono");
        if (enabled) clock.start(300);
    }

public:
    WavelogBridge(Radio &r, std::function<bool()> simulated, QWidget *owner)
        : QObject(owner), radio(r), simulator(simulated) {
        connect(&clock, &QTimer::timeout, this, &WavelogBridge::tick);
        connect(&http, &QTcpServer::newConnection, this, &WavelogBridge::acceptHttp);
        connect(&ws, &QWebSocketServer::originAuthenticationRequired, this,
                [this](QWebSocketCorsAuthenticator *auth) {
                    auth->setAllowed(enabled && auth->origin() == origin);
                });
        connect(&ws, &QWebSocketServer::newConnection, this, [this] {
            while (auto *c = ws.nextPendingConnection()) {
                c->setParent(this);
                clients << c;
                connect(c, &QWebSocket::disconnected, this, [this, c] {
                    clients.removeAll(c);
                    c->deleteLater();
                });
                c->sendTextMessage(R"({"type":"welcome","message":"590Ctrl"})");
                refresh = 0;
            }
        });
        configure();
    }

    ~WavelogBridge() override {
        if (pending) pending->disconnect(this);
        for (auto *c : clients) c->disconnect(this);
    }

    // A QSO is a single explicit write, independent of the periodic CAT POST.
    void logQso(const QByteArray &adif, std::function<void(QString, bool)> done) {
        const int id = QSettings().value("wavelog/stationId", 0).toInt();
        if (!enabled || id <= 0) {
            done(tr("W Tools → Wavelog… włącz integrację, podaj klucz z zapisem i ID stacji."), true);
            return;
        }
        if (!ready()) {
            done(tr("Połącz się z radiem. Zapis z symulatora lub pamięci jest wyłączony."), true);
            return;
        }
        QUrl url = endpoint;
        url.setPath(url.path().chopped(5) + QStringLiteral("qso")); // /api/radio → /api/qso
        const QJsonObject data{{"key", key}, {"station_profile_id", id},
                               {"type", "adif"}, {"string", QString::fromUtf8(adif)}};
        QNetworkRequest req(url);
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        req.setTransferTimeout(15000);
        auto *reply = network.post(req, json(data).toUtf8());
        connect(reply, &QNetworkReply::finished, this, [reply, done] {
            reply->deleteLater();
            const int code = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const auto body = QJsonDocument::fromJson(reply->readAll()).object();
            const auto status = body.value("status").toString();
            if (reply->error() == QNetworkReply::NoError && (code == 201 || code == 200)
                && status == "created" && body.value("adif_count").toInt(-1) == 1
                && body.value("adif_errors").toInt(-1) == 0) {
                done(tr("Wavelog potwierdził zapis QSO."), false);
            } else if (code == 401 || code == 403) {
                done(tr("Wavelog odrzucił zapis. Sprawdź ID stacji i uprawnienia klucza API."), true);
            } else if (code == 400 || status == "abort" || status == "failed") {
                done(tr("Wavelog odrzucił dane QSO. Sprawdź znak, emisję i raporty."), true);
            } else {
                done(tr("Brak potwierdzenia zapisu (%1). Sprawdź dziennik przed ponowną próbą.")
                         .arg(code ? QString("HTTP %1").arg(code) : QStringLiteral("błąd połączenia")), true);
            }
        });
    }

    void edit(QWidget *owner) {
        QDialog dialog(owner);
        dialog.setWindowTitle("Wavelog · 590Ctrl");
        auto *form = new QFormLayout(&dialog);
        QSettings prefs;
        prefs.beginGroup("wavelog");
        auto *on = new QCheckBox("Włącz integrację z Wavelog");
        on->setChecked(enabled);
        form->addRow(on);
        auto *url = new QLineEdit(prefs.value("url").toString());
        url->setPlaceholderText("https://log.example.org/index.php");
        url->setMinimumWidth(310);
        form->addRow("Adres Waveloga", url);
        auto *secret = new QLineEdit(key);
        secret->setEchoMode(QLineEdit::Password);
        form->addRow("Klucz API z zapisem", secret);
        form->addRow(new QLabel("Klucz zostanie zapisany lokalnie w ustawieniach bez szyfrowania."));
        auto *label = new QLineEdit(name);
        form->addRow("Nazwa radia", label);
        auto *station = new QSpinBox;
        station->setRange(0, 2147483647);
        station->setSpecialValueText(tr("Nie ustawiono"));
        station->setValue(prefs.value("stationId", 0).toInt());
        station->setToolTip(tr("Numer profilu lokalizacji stacji w Wavelog (station_profile_id). Wymagany do zapisu QSO."));
        form->addRow(tr("ID stacji (QSO)"), station);
        auto *live = new QCheckBox("Status na żywo · WebSocket 54322");
        live->setChecked(prefs.value("ws", true).toBool());
        form->addRow(live);
        auto *tuneBox = new QCheckBox("Zezwól na QSY z Waveloga · HTTP 54321");
        tuneBox->setChecked(prefs.value("qsy", false).toBool());
        form->addRow(tuneBox);
        auto *modes = new QCheckBox("Zmieniaj też emisję przy QSY");
        modes->setChecked(changeMode);
        modes->setEnabled(tuneBox->isChecked());
        connect(tuneBox, &QCheckBox::toggled, modes, &QWidget::setEnabled);
        form->addRow(modes);
        indicator = new QLabel(status);
        form->addRow("Stan", indicator.data());
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
        form->addRow(buttons);
        connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::clicked, &dialog, [&](QAbstractButton *button) {
            const auto role = buttons->buttonRole(button);
            if (role != QDialogButtonBox::ApplyRole && role != QDialogButtonBox::AcceptRole) return;
            const auto target = api(url->text());
            if (on->isChecked() && (!target.isValid() || secret->text().trimmed().isEmpty() || label->text().trimmed().isEmpty())) {
                QMessageBox::warning(&dialog, "Wavelog", "Podaj adres HTTP lub HTTPS, klucz API i nazwę radia.");
                return;
            }
            if (on->isChecked() && target.scheme() == "http" &&
                QMessageBox::question(&dialog, "Wavelog", "HTTP przesyła klucz bez szyfrowania. Kontynuować?",
                                      QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) return;
            prefs.setValue("enabled", on->isChecked());
            prefs.setValue("url", url->text().trimmed());
            prefs.setValue("key", secret->text().trimmed());
            prefs.setValue("name", label->text().trimmed());
            prefs.setValue("stationId", station->value());
            prefs.setValue("ws", live->isChecked());
            prefs.setValue("qsy", tuneBox->isChecked());
            prefs.setValue("mode", modes->isChecked());
            prefs.sync();
            configure();
            if (role == QDialogButtonBox::AcceptRole) dialog.accept();
        });
        dialog.exec();
    }
};

} // namespace ts590
