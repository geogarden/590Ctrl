#pragma once
#include <QWidget>
class Waterfall;
class QLabel;
class QPushButton;
class Panadapter final : public QWidget {
public:
    Panadapter();
    void feed(const QList<float> &stereo);
    void status(const QString &label, bool receiving, int pitch);
    bool wanted() const;
private:
    Waterfall *view;
    QLabel *info;
    QPushButton *pause;
    bool live = false;
};
