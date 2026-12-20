#include "Panadapter.h"
#include <QDoubleSpinBox>
#include <QSpinBox>
#include <QSignalBlocker>
#include <memory>
#include <utility>
#include "PanSpectrum.h"
#include <rtl-sdr.h>

#include <QComboBox>
#include <QDialog>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QThread>
#include <QTimer>
#include <QVBoxLayout>
#include <atomic>
#include <functional>
#include <cstring>
#include <QPolygonF>
#include <QWheelEvent>
#include <QLinearGradient>
#include <QPen>
#include <QFont>
#include <QByteArray>
#include <QKeyEvent>
#include <mutex>

namespace {


// Only this worker owns the device. A one-frame mailbox bounds GUI latency.
class Receiver final : public QThread {
    std::mutex lock;
    pan::Frame latest;
    QString error;
    std::vector<int> available;
    void fail(const QString &message) {
        std::lock_guard guard(lock);
        error = message;
    }
    void run() override {
        int index = serial.isEmpty() ? fallbackIndex : rtlsdr_get_index_by_serial(serial.constData());
        rtlsdr_dev_t *raw = nullptr;
        if (index < 0 || rtlsdr_open(&raw, index) < 0 || !raw)
            return fail("Nie można otworzyć SDR. Sprawdź USB i inne programy.");
        std::unique_ptr<rtlsdr_dev_t, decltype(&rtlsdr_close)> device(raw, rtlsdr_close);
        pan::Spectrum fft;
        if (!fft.ready() || rtlsdr_set_sample_rate(raw, pan::rate) < 0)
            return fail("Błąd FFT lub próbkowania SDR");
        std::vector<int> steps;
        const int n=rtlsdr_get_tuner_gains(raw,nullptr);
        if (n>0 && n<=1024) {
            steps.resize(n);
            if (rtlsdr_get_tuner_gains(raw,steps.data())!=n) steps.clear();
            std::sort(steps.begin(),steps.end());
        }
        { std::lock_guard guard(lock); available=steps; }
        int lastGain=automatic;
        int center = 0;
        std::vector<uint8_t> iq(2 * pan::size);
        while (!isInterruptionRequested()) {
            const int view = requested.load();
            if (!pan::valid(view)) { msleep(50); continue; }
            bool changed = pan::recapture(center, view);
            if (changed) {
                // Place the DC notch outside the centre of the displayed band.
                center = pan::captureCenter(view);
                int mode = pan::direct(view) ? 2 : 0;
                if (rtlsdr_get_direct_sampling(raw) != mode) {
                    // Switching also retunes the OLD frequency, possibly outside the tuner range.
                    rtlsdr_set_direct_sampling(raw, mode);
                    if (rtlsdr_get_direct_sampling(raw) != mode)
                        return fail("Błąd zmiany trybu SDR");
                }
                if (rtlsdr_set_center_freq(raw,center)<0) return fail("Nie można dostroić SDR");
            }
            const int target=steps.empty() ? automatic : gain.load();
            if (!pan::direct(view) && (changed || target!=lastGain)) {
                const bool manual=target!=automatic;
                if (rtlsdr_set_tuner_gain_mode(raw,manual ? 1 : 0)<0)
                    return fail("Błąd ustawienia trybu wzmocnienia SDR");
                if (manual) {
                    const int value=*std::min_element(steps.begin(),steps.end(),[target](int a,int b){
                        return std::abs(a-target)<std::abs(b-target);
                    });
                    if (rtlsdr_set_tuner_gain(raw,value)<0)
                        return fail("Błąd wzmocnienia SDR. Wybierz Auto.");
                }
                lastGain=target;
                changed=true;
            }
            if (changed && rtlsdr_reset_buffer(raw)<0) return fail("Błąd bufora SDR");
            int bytes = 0;
            if (rtlsdr_read_sync(raw, iq.data(), int(iq.size()), &bytes) < 0 || bytes != int(iq.size()))
                return fail("Przerwany odczyt USB");
            if (changed || paused.load()) continue;
            auto next = fft.transform(iq.data(), center);
            std::lock_guard guard(lock);
            latest = std::move(next);
        }
    }
public:
    static constexpr int automatic=-10000;
    std::atomic<int> gain{automatic};
    std::vector<int> gains() { std::lock_guard guard(lock); return available; }
    QByteArray serial;
    int fallbackIndex = 0;
    std::atomic<int> requested{0};
    std::atomic<bool> paused{false};
    ~Receiver() override { requestInterruption(); wait(); }
    void begin() {
        { std::lock_guard guard(lock); error.clear(); latest = {}; available.clear(); }
        start();
    }
    QString message() { std::lock_guard guard(lock); return error; }
    pan::Frame take() { std::lock_guard guard(lock); return std::exchange(latest, pan::Frame{}); }
};

class SdrPlot final : public QWidget {
    QImage history;
    std::vector<float> levels, peaks;
    int cursor = -1;
    int graphWidth() const { return std::max(1, width() - 48); }
    int at(int x) const { return view + qRound(span * ((x - 40.) / graphWidth() - .5)); }
    QColor shade(float v) const {
        static const QColor colors[3][6] = {
            {0x030921,0x0a317e,0x008dde,0x45e6c6,0xffcf38,0xff5620},
            {0x090414,0x371451,0x91204b,0xf56326,0xffcb47,0xfffbea},
            {0x010914,0x072b56,0x0a5890,0x008ec4,0x62dcec,0xeafeff}
        };
        double t = std::clamp((v + floorDepth) * contrast / 10000., 0., 1.) * 5;
        int i = std::min(int(t), 4);
        const auto *c = colors[paletteIndex];
        auto mix = [f=t-i](int a, int b) { return qRound(a + (b-a)*f); };
        return QColor(mix(c[i].red(),c[i+1].red()), mix(c[i].green(),c[i+1].green()),
                      mix(c[i].blue(),c[i+1].blue()));
    }
public:
    int view = 7025000, span = 50000;
    int topDb=-20, spanDb=100;
    bool limits(int &noise,int &strong) const {
        if (levels.empty()) return false;
        auto sample=levels;
        auto q=sample.begin()+sample.size()/4;
        std::nth_element(sample.begin(),q,sample.end());
        noise=qRound(*q);
        strong=int(std::ceil(*std::max_element(sample.begin(),sample.end())));
        return true;
    }
    int floorDepth = 100, contrast = 145, speed = 2, paletteIndex = 0;
    bool peak = true, live = false;
    QString status;
    std::function<void(int)> tune, zoom;
    SdrPlot() { setToolTip("Kliknij, aby wyśrodkować widmo SDR · rolka zmienia zakres"); setMinimumSize(260,190); setMouseTracking(true); setCursor(Qt::CrossCursor); }
    void clear() { history = {}; levels.clear(); peaks.clear(); update(); }
    void append(const pan::Frame &frame) {
        const int w = graphWidth(), h = height() - height()*2/5 - 26;
        auto values = frame.pixels(view,span,w);
        if (values.empty()) return;
        if (history.size() != QSize(w,h)) {
            history = QImage(w,h,QImage::Format_RGB32);
            history.fill(0x030921);
            peaks.clear();
        }
        levels = std::move(values);
        if (peaks.empty()) peaks = levels;
        const int stride = history.bytesPerLine();
        auto *bits = history.bits();
        std::memmove(bits + stride*speed,bits,stride*(h-speed));
        for (int i=0;i<w;++i) {
            peaks[i] = std::max(peaks[i]-.45f,levels[i]);
            auto rgb = shade(levels[i]).rgb();
            for (int j=0;j<speed;++j) history.setPixel(i,j,rgb);
        }
        update();
    }
    void resizeEvent(QResizeEvent *) override { clear(); }
    void mouseMoveEvent(QMouseEvent *e) override { cursor=int(e->position().x()); update(); }
    void leaveEvent(QEvent *) override { cursor=-1; update(); }
    void mousePressEvent(QMouseEvent *e) override {
        int x=int(e->position().x());
        if (live && !levels.empty() && e->button()==Qt::LeftButton && x>=40 && x<width()-8)
            tune(at(x));
    }
    void wheelEvent(QWheelEvent *e) override { zoom(e->angleDelta().y()>0 ? -1 : 1); e->accept(); }
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(), QColor("#070e19"));
        int w=graphWidth(), h=height()*2/5, y=h+26;
        QFont font=p.font(); font.setPixelSize(11); p.setFont(font);
        if (!history.isNull()) p.drawImage(QRect(40,y,w,height()-y),history);
        for (int i=0;i<=4;++i) {
            int top=8+(h-12)*i/4;
            p.setPen(QColor("#26354a")); p.drawLine(40,top,40+w,top);
            p.setPen(QColor("#a1b7cf")); p.drawText(0,top-8,36,16,Qt::AlignCenter,QString::number(topDb-i*spanDb/4));
        }
        int ticks=std::max(2,w/98);
        for (int i=0;i<=ticks;++i) {
            int x=40+w*i/ticks;
            p.setPen(QColor("#26354a")); p.drawLine(x,0,x,h);
            p.setPen(QColor("#afc3df"));
            p.drawText(std::clamp(x-45,0,width()-90),h,90,26,Qt::AlignCenter,
                       QString::number(at(x)/1e6,'f',span<=10000?4:3));
        }
        auto trace=[&](const std::vector<float> &v, QColor pen, bool fill) {
            if (v.empty()) return;
            QPolygonF path;
            for (int i=0;i<int(v.size());++i)
                path << QPointF(40+i*double(w)/v.size(),8+(h-12)*std::clamp((topDb-double(v[i]))/spanDb,0.,1.));
            p.setPen(pen); p.drawPolyline(path);
            if (fill) {
                path << QPointF(40+w,h) << QPointF(40,h);
                QLinearGradient g(0,0,0,h);
                g.setColorAt(0,QColor(35,180,255,170)); g.setColorAt(1,QColor(13,66,156,25));
                p.setPen(Qt::NoPen); p.setBrush(g); p.drawPolygon(path);
            }
        };
        trace(levels,QColor("#57ddff"),true);
        if (peak) trace(peaks,QColor(255,189,78,140),false);
        p.setPen(QColor("#ff9940"));
        p.drawLine(40+w/2,0,40+w/2,h);
        p.drawLine(40+w/2,y,40+w/2,height());
        if (cursor>=40 && cursor<40+w) {
            p.setPen(QPen(Qt::white,1,Qt::DashLine)); p.drawLine(cursor,0,cursor,height());
            int left=std::clamp(cursor-55,0,width()-110);
            p.fillRect(left,0,110,21,QColor("#283d56")); p.setPen(Qt::white);
            p.drawText(left,0,110,21,Qt::AlignCenter,QString::number(at(cursor)/1e6,'f',6)+" MHz");
        }
        if (!status.isEmpty()) {
            p.fillRect(0,y,width(),height()-y,QColor(5,12,25,175)); p.setPen(QColor("#ffc486"));
            p.drawText(10,y,width()-20,height()-y,Qt::AlignCenter|Qt::TextWordWrap,status);
        }
    }
};

class Panel final : public QWidget {
    QDoubleSpinBox *dial = new QDoubleSpinBox;
    Receiver rx;
    SdrPlot *plot = new SdrPlot;
    QComboBox *devices = new QComboBox;
    QComboBox *range = new QComboBox;
    QPushButton *start = new QPushButton("Start");
    QPushButton *freeze = new QPushButton("Pauza");
    QLabel *info = new QLabel;
    QSlider *rf=new QSlider(Qt::Horizontal);
    QLabel *gainLabel=new QLabel;
    std::vector<int> gains;
    void updateGain() {
        const int value=rx.gain.load();
        const bool direct=pan::direct(plot->view);
        rf->setEnabled(!direct && !gains.empty());
        const QString label=direct ? "Q-Branch" :
            value==Receiver::automatic ? "Auto" : QLocale().toString(value/10.,'f',1)+" dB";
        if (gainLabel->text()!=label) gainLabel->setText(label);
    }
    bool running = false;

    static QString key(const QString &item) { return "panadapter/" + item; }
    void scan() {
        devices->clear();
        const QString saved = QSettings().value(key("serial")).toString();
        int match = -1;
        const int count = int(rtlsdr_get_device_count());
        for (int i=0; i<count; ++i) {
            char sn[256]{};
            if (rtlsdr_get_device_usb_strings(i,nullptr,nullptr,sn)<0) continue;
            const QString serial = QString::fromLatin1(sn);
            devices->addItem("RTL-SDR · " + (serial.isEmpty() ? QString::number(i) : serial),serial);
            devices->setItemData(devices->count()-1, i, Qt::UserRole+1);
            if (serial==saved) match=devices->count()-1;
        }
        if (!saved.isEmpty() && match<0) devices->setCurrentIndex(-1);
        else if (match>=0) devices->setCurrentIndex(match);
        devices->setPlaceholderText("Wybierz SDR");
    }
    void refresh() {
        rx.paused=freeze->isChecked();
        rx.requested=plot->view;
        plot->live=running && !rx.paused.load() && rx.isRunning();
        if (!running) plot->status=rx.message().isEmpty() ? "Podłącz RTL-SDR i kliknij Start" : rx.message();
        else if (freeze->isChecked()) plot->status="Pauza";
        else plot->status.clear();
        const QString label=QString("%1 · dBFS").arg(pan::direct(plot->view) ? "Q-Branch" : "R820T");
        if (info->text()!=label) info->setText(label);
        if (running && rx.isRunning() && gains.empty()) {
            gains=rx.gains();
            if (!gains.empty()) {
                const QSignalBlocker block(rf);
                rf->setRange(0,int(gains.size()));
                int pos=0;
                const int target=rx.gain.load();
                if (target!=Receiver::automatic) {
                    pos=1+int(std::min_element(gains.begin(),gains.end(),[target](int a,int b){
                        return std::abs(a-target)<std::abs(b-target);
                    })-gains.begin());
                    rx.gain=gains[pos-1];
                }
                rf->setValue(pos);
            }
        }
        updateGain();
        if (plot->live) {
            auto frame=rx.take();
            if (frame.center) plot->append(frame);
        }
        plot->update();
    }
public:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        if (!running && devices->count()==0) scan();
        refresh();
    }
    Panel() {
        auto *layout=new QVBoxLayout(this);
        auto *top=new QHBoxLayout;
        layout->addLayout(top);
        auto *scanButton=new QPushButton("↻");
        start->setToolTip("Osobna antena RX. Podgląd nie steruje radiem. Pauza nie chroni wejścia SDR przed sygnałem TX.");
        scanButton->setToolTip("Odśwież odbiorniki");
        top->addWidget(devices,1); top->addWidget(scanButton); top->addWidget(start);
        top->addWidget(freeze);
        auto *full=new QPushButton("⛶");
        full->setToolTip("Pełny ekran · Esc aby wrócić"); top->addWidget(full);
        auto *tuning=new QHBoxLayout;
        layout->addLayout(tuning);
        tuning->addWidget(new QLabel("SDR · RX"));
        dial->setDecimals(6);
        dial->setRange(pan::minimumHz/1e6,pan::maximumHz/1e6);
        dial->setKeyboardTracking(false);
        dial->setSuffix(" MHz");
        dial->setToolTip("Środek widma · Enter zatwierdza · kliknięcie na wykresie stroi tylko SDR");
        int saved=QSettings().value(key("sdrHz"),plot->view).toInt();
        if (pan::valid(saved)) plot->view=saved;
        dial->setValue(plot->view/1e6);
        tuning->addWidget(dial,1);
        auto *step=new QComboBox;
        for (int hz : {10,100,1000,5000,10000,25000,100000,1000000})
            step->addItem(hz<1000 ? QString::number(hz)+" Hz" : QString::number(hz/1000)+" kHz",hz);
        step->setToolTip("Krok strojenia SDR");
        step->setCurrentIndex(std::clamp(QSettings().value(key("step"),2).toInt(),0,step->count()-1));
        dial->setSingleStep(step->currentData().toInt()/1e6);
        connect(step,&QComboBox::currentIndexChanged,this,[this,step](int i){
            dial->setSingleStep(step->itemData(i).toInt()/1e6);
            QSettings().setValue(key("step"),i);
        });
        tuning->addWidget(new QLabel("Krok"));
        tuning->addWidget(step);
        tuning->addWidget(info);
        connect(dial,&QDoubleSpinBox::valueChanged,this,[this](double mhz){
            plot->view=qRound(mhz*1e6);
            plot->clear();
            rx.take();
            QSettings().setValue(key("sdrHz"),plot->view);
            refresh();
        });
        layout->addWidget(plot,1);
        auto *tools=new QHBoxLayout;
        layout->addLayout(tools);
        for (int k : {5,10,25,50,100,200,500}) range->addItem(QString::number(k)+" kHz",k*1000);
        auto *colors=new QComboBox;
        colors->addItems({"Klasyczna","Ognista","Błękitna"});
        auto *hold=new QPushButton("Szczyty");
        tools->addWidget(range); tools->addWidget(colors); tools->addWidget(hold);
        auto *fit=new QPushButton("Dopasuj");
        fit->setToolTip("Ustaw skalę widma i jasność wodospadu według aktualnego sygnału");
        tools->addWidget(fit);
        auto *gainRow=new QHBoxLayout;
        layout->addLayout(gainRow);
        gainRow->addWidget(new QLabel("Wzmocnienie RF"));
        rf->setObjectName("rfGain");
        rf->setRange(0,0);
        rf->setMinimumWidth(55);
        rf->setToolTip("Skrajnie w lewo = Auto. Ręczne wzmocnienie działa tylko z tunerem od 25 MHz.");
        rx.gain=std::clamp(QSettings().value(key("rfTenths"),Receiver::automatic).toInt(),Receiver::automatic,1000);
        gainRow->addWidget(rf,1);
        gainLabel->setMinimumWidth(76);
        gainRow->addWidget(gainLabel);
        connect(rf,&QSlider::valueChanged,this,[this](int i){
            if (i<0 || i>int(gains.size())) return;
            rx.gain=i ? gains[i-1] : Receiver::automatic;
            QSettings().setValue(key("rfTenths"),rx.gain.load());
            plot->clear();
            rx.take();
            updateGain();
        });
        auto scale=[&](QString text,QString id,int lo,int hi,int &v) {
            auto *box=new QSpinBox;
            box->setObjectName(id);
            box->setRange(lo,hi);
            box->setSingleStep(4);
            box->setSuffix(" dB");
            box->setValue(QSettings().value(key(id),v).toInt());
            v=box->value();
            gainRow->addWidget(new QLabel(text));
            gainRow->addWidget(box);
            connect(box,&QSpinBox::valueChanged,this,[this,id,&v](int x){
                v=x; plot->update(); QSettings().setValue(key(id),x);
            });
            return box;
        };
        auto *topDb=scale("Góra","topDb",-120,0,plot->topDb);
        topDb->setSuffix(" dBFS");
        auto *spanDb=scale("Zakres","spanDb",12,140,plot->spanDb);
        auto *sliders=new QHBoxLayout;
        layout->addLayout(sliders);
        auto slider=[&](QString name,QString option,int lo,int hi,int &value) {
            auto *s=new QSlider(Qt::Horizontal);
            s->setObjectName(option); s->setMinimumWidth(32); s->setRange(lo,hi);
            s->setValue(QSettings().value(key(option),value).toInt());
            value=s->value();
            sliders->addWidget(new QLabel(name)); sliders->addWidget(s,1);
            connect(s,&QSlider::valueChanged,this,[&value](int v){value=v;});
            connect(s,&QSlider::valueChanged,this,[option](int v){QSettings().setValue(key(option),v);});
            return s;
        };
        auto *depth=slider("Wodospad","level",20,155,plot->floorDepth);
        auto *contrast=slider("Kontrast","contrast",50,500,plot->contrast);
        connect(fit,&QPushButton::clicked,this,[this,depth,contrast,topDb,spanDb]{
            int noise,strong;
            if (!plot->limits(noise,strong)) return;
            const int upper=std::min(0,std::max(strong+5,noise+18));
            topDb->setValue(upper);
            spanDb->setValue(4*((upper-noise+11)/4));
            depth->setValue(5-noise);
            contrast->setValue(10000/std::max(20,strong-noise+8));
        });
        slider("Tempo","speed",1,5,plot->speed);
        auto option=[this](QPushButton *b,QString name) {
            b->setCheckable(true);
            b->setChecked(QSettings().value(key(name),true).toBool());
            connect(b,&QPushButton::toggled,this,[name](bool v){QSettings().setValue(key(name),v);});
        };
        option(hold,"peak");
        plot->peak=hold->isChecked();
        connect(hold,&QPushButton::toggled,this,[this](bool on){plot->peak=on;});
        freeze->setCheckable(true);
        connect(freeze,&QPushButton::toggled,this,[this](bool on){freeze->setText(on?"Wznów":"Pauza");refresh();});
        connect(range,&QComboBox::currentIndexChanged,this,[this](int i){
            plot->span=range->itemData(i).toInt(); plot->clear(); QSettings().setValue(key("span"),i);
        });
        range->setCurrentIndex(std::clamp(QSettings().value(key("span"),3).toInt(),0,6));
        plot->span=range->currentData().toInt();
        connect(colors,&QComboBox::currentIndexChanged,this,[this](int i){
            plot->paletteIndex=i; plot->clear(); QSettings().setValue(key("palette"),i);
        });
        colors->setCurrentIndex(std::clamp(QSettings().value(key("palette"),0).toInt(),0,2));
        plot->zoom=[this](int delta){range->setCurrentIndex(std::clamp(range->currentIndex()+delta,0,6));};
        plot->tune=[this](int hz){
            if (plot->live && running && rx.isRunning() && pan::valid(hz) && !freeze->isChecked())
                dial->setValue(hz/1e6);
        };
        connect(scanButton,&QPushButton::clicked,this,&Panel::scan);
        connect(start,&QPushButton::clicked,this,[this,scanButton]{
            if (running) { rx.requestInterruption(); start->setEnabled(false); return; }
            if (devices->currentIndex()<0) {
                scan();
                if (devices->currentIndex()<0) {
                    devices->setPlaceholderText(devices->count() ? "Wybierz SDR" : "Brak SDR");
                    return;
                }
            }
            rx.fallbackIndex=devices->currentData(Qt::UserRole+1).toInt();
            rx.serial=devices->currentData().toString().toLatin1();
            QSettings().setValue(key("serial"),QString::fromLatin1(rx.serial));
            gains.clear();
            running=true;
            plot->clear(); freeze->setChecked(false);
            devices->setEnabled(false); scanButton->setEnabled(false); start->setText("Stop");
            refresh(); rx.begin();
        });
        connect(&rx,&QThread::finished,this,[this,scanButton]{
            running=false;
            start->setEnabled(true); start->setText("Start");
            devices->setEnabled(true); scanButton->setEnabled(true);
            plot->clear(); refresh();
        });
        connect(full,&QPushButton::clicked,this,[this,layout]{
            auto *dialog=new QDialog(this);
            dialog->setWindowTitle("590Ctrl · Panadapter · Esc");
            auto *box=new QVBoxLayout(dialog);
            auto *back=new QPushButton("Wróć · Esc");
            box->addWidget(back,0,Qt::AlignRight);
            box->addWidget(plot,1);
            connect(back,&QPushButton::clicked,dialog,&QDialog::reject);
            connect(dialog,&QDialog::finished,this,[this,layout,dialog]{
                layout->insertWidget(2,plot,1); plot->show(); dialog->deleteLater();
            });
            dialog->setWindowModality(Qt::WindowModal);
            dialog->showFullScreen();
        });
        auto *clock=new QTimer(this);
        connect(clock,&QTimer::timeout,this,[this]{if (isVisible() || plot->isVisible()) refresh();});
        clock->start(40);
        refresh();
    }
};
}
QWidget *createPanadapter(ts590::Radio *) { return new Panel; }
