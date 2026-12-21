#include "Panadapter.h"
#include "AudioSpectrum.h"
#include <QComboBox>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QSlider>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

class Waterfall final : public QWidget {
public:
    ts590::AudioSpectrum dsp{0,3600,10};
    static constexpr int bins=361, columns=500;
    QImage history{columns,bins,QImage::Format_RGB32};
    int head=0, low=0, high=3000, seconds=12, floorDb=-76, range=55, pitch=0;
    int cursor=-1;
    float peak=-140;
    Waterfall() {
        setMinimumSize(250,148);
        setMouseTracking(true);
        history.fill(0);
    }
    void clear() {
        history.fill(0); head=0; dsp.reset(); peak=-140; update();
    }
    void append() {
        const auto &levels=dsp.levels();
        peak=-140;
        for(int i=0;i<bins;++i) {
            if(i*10>=low && i*10<=high) peak=std::max(peak,levels[i]);
            history.setPixel(head,bins-1-i,qRgb(qBound(0,qRound(levels[i]+140),140),0,0));
        }
        head=(head+1)%columns;
        update();
    }
    static QRgb color(double v) {
        static constexpr QRgb ramp[]={0xff020e28,0xff052458,0xff00589a,0xff00afce,
                                      0xff45f4ed,0xffc1ffe4,0xffffed73,0xfffffcf0};
        double x=qBound(0.,v,1.)*7;
        int n=std::min(int(x),6);
        auto mix=[&](int a,int b){return qRound(a+(b-a)*(x-n));};
        auto a=ramp[n], b=ramp[n+1];
        return qRgb(mix(qRed(a),qRed(b)),mix(qGreen(a),qGreen(b)),mix(qBlue(a),qBlue(b)));
    }
    QRect chart() const { return QRect(48,12,width()-60,height()-39); }
    void mouseMoveEvent(QMouseEvent *e) override {
        cursor=chart().contains(e->pos())?e->pos().y():-1; update();
    }
    void leaveEvent(QEvent *) override {cursor=-1;update();}
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.fillRect(rect(),QColor("#081420"));
        const QRect r=chart();
        const int count=seconds*25, rows=(high-low)/10+1;
        QRgb lut[141];
        for(int i=0;i<=140;++i) lut[i]=color((i-140-floorDb)/double(range));
        QImage strip(count,rows,QImage::Format_RGB32);
        for(int y=0;y<rows;++y) {
            auto line=reinterpret_cast<QRgb*>(strip.scanLine(y));
            auto src=reinterpret_cast<const QRgb*>(history.constScanLine(bins-1-high/10+y));
            for(int x=0;x<count;++x) line[x]=lut[qRed(src[(head+columns-count+x)%columns])];
        }
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(r,strip);
        auto f=font(); f.setPixelSize(11);p.setFont(f);
        auto pos=[&](int hz){return r.bottom()-qRound((hz-low)*(r.height()-1.)/(high-low));};
        int step=100;
        for(int d:{100,200,250,500,1000}) {
            step=d;
            if(d*r.height()>=(high-low)*21) break;
        }
        for(int hz=((low+step-1)/step)*step;hz<=high;hz+=step) {
            int y=pos(hz);
            p.setPen(QColor(160,205,255,37));p.drawLine(r.left(),y,r.right(),y);
            p.setPen(QColor("#adcae2"));p.drawText(0,y-9,41,18,Qt::AlignRight|Qt::AlignVCenter,QString::number(hz));
        }
        for(int i=0;i<=4;++i) {
            int x=r.left()+(r.width()-1)*i/4;
            p.setPen(QColor(155,205,240,38));p.drawLine(x,r.top(),x,r.bottom());
            p.setPen(QColor("#9eb9d1"));
            p.drawText(x-20-(i==4?8:0),r.bottom()+4,40,18,Qt::AlignCenter,
                       i==4?"teraz":QString("−%1 s").arg(seconds*(4-i)/4));
        }
        p.drawText(7,r.bottom()+17,"Hz");
        auto mark=[&](int y,QString label,QColor c){
            p.setPen(QPen(c,1,Qt::DashLine));p.drawLine(r.left(),y,r.right(),y);
            QRect tag(r.right()-89,qBound(r.top(),y-9,r.bottom()-18),89,18);
            p.fillRect(tag,QColor("#091728"));p.setPen(c);p.drawText(tag,Qt::AlignCenter,label);
        };
        if(pitch>0 && pitch>=low && pitch<=high)
            mark(pos(pitch),QString("CW  %1 Hz").arg(pitch),QColor("#ffc36b"));
        if(cursor>=r.top() && cursor<=r.bottom())
            mark(cursor,QString("%1 Hz").arg(low+qRound((r.bottom()-cursor)*(high-low)/double(r.height()-1))),Qt::white);
    }
};

Panadapter::Panadapter() {
    auto layout=new QVBoxLayout(this);
    layout->setContentsMargins(2,4,2,2);
    auto top=new QHBoxLayout;
    layout->addLayout(top);
    info=new QLabel("Audio USB");
    info->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    top->addWidget(info,1);
    pause=new QPushButton("Pauza");pause->setCheckable(true);
    top->addWidget(pause);
    auto clear=new QPushButton("Wyczyść");top->addWidget(clear);
    view=new Waterfall;layout->addWidget(view,1);
    connect(clear,&QPushButton::clicked,view,&Waterfall::clear);
    connect(pause,&QPushButton::toggled,this,[this](bool on){pause->setText(on?"Wznów":"Pauza");});
    auto row=new QHBoxLayout;layout->addLayout(row);
    auto band=new QComboBox;
    band->addItems({"0–3000 Hz","300–1000 Hz","0–1500 Hz","0–3600 Hz"});
    row->addWidget(band);
    auto speed=new QComboBox;speed->addItems({"4 s","8 s","12 s","20 s"});row->addWidget(speed);
    auto option=[this](QComboBox *box,QString key,int def,auto apply){
        box->setCurrentIndex(qBound(0,QSettings().value(key,def).toInt(),box->count()-1));
        apply(box->currentIndex());
        connect(box,&QComboBox::currentIndexChanged,this,[this,key,apply](int i){
            if(i<0) return;
            apply(i);QSettings().setValue(key,i);view->update();
        });
    };
    option(band,"rxScope/band",0,[this](int i){
        const int ends[]={3000,1000,1500,3600};
        view->low=i==1?300:0;view->high=ends[i];
    });
    option(speed,"rxScope/time",2,[this](int i){view->seconds=(i==3?20:(i+1)*4);});
    auto levels=new QHBoxLayout;layout->addLayout(levels);
    auto slider=[this,levels](QString text,QString key,int min,int max,int *v){
        auto label=new QLabel;levels->addWidget(label);
        auto control=new QSlider(Qt::Horizontal);control->setRange(min,max);
        control->setValue(QSettings().value(key,*v).toInt());levels->addWidget(control,1);
        auto change=[this,label,text,v](int value){
            *v=value;label->setText(QString("%1 %2 dB").arg(text).arg(value));view->update();
        };
        change(control->value());
        connect(control,&QSlider::valueChanged,this,[change,key](int value){change(value);QSettings().setValue(key,value);});
    };
    slider("Tło","rxScope/floor",-130,-25,&view->floorDb);
    slider("Zakres","rxScope/range",15,100,&view->range);
    auto scale=new QLabel;QImage bar(156,9,QImage::Format_RGB32);
    for(int x=0;x<156;++x) for(int y=0;y<9;++y) bar.setPixel(x,y,Waterfall::color(x/155.));
    scale->setPixmap(QPixmap::fromImage(bar));scale->setScaledContents(true);
    scale->setMaximumHeight(9);scale->setMinimumWidth(15);scale->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
    row->addSpacing(8);row->addWidget(scale,1);
    auto peak=new QLabel;peak->setMinimumWidth(peak->fontMetrics().horizontalAdvance("Szczyt −140 dBFS")+10);peak->setObjectName("rxPeak");row->addWidget(peak);
}
bool Panadapter::wanted() const {return isVisible() && !pause->isChecked();}
void Panadapter::status(const QString &label,bool receiving,int pitch) {
    if(live!=receiving) view->dsp.reset();
    live=receiving;
    info->setText(pause->isChecked()?"Pauza":label);
    info->setToolTip(label);
    if(view->pitch!=pitch){view->pitch=pitch;view->update();}
    findChild<QLabel*>("rxPeak")->setText(live && view->peak>-140?
        QString("Szczyt %1 dBFS").arg(qRound(view->peak)):"— dBFS");
}
void Panadapter::feed(const QList<float> &stereo) {
    if(!live || !wanted()) return;
    float mono[ts590::AudioSpectrum::kHop];
    for(qsizetype i=0;i<stereo.size()/2;) {
        const auto n=std::min<qsizetype>(ts590::AudioSpectrum::kHop,stereo.size()/2-i);
        for(int j=0;j<n;++j) mono[j]=.5f*(stereo[2*(i+j)]+stereo[2*(i+j)+1]);
        if(view->dsp.push(mono,n)) view->append();
        i+=n;
    }
}
