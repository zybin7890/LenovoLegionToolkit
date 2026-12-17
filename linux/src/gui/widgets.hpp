#pragma once
#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QToolButton>
#include <QFrame>
#include <QPixmap>

namespace ui {
inline QString str(const std::string& s) { return QString::fromStdString(s); }

inline QLabel* label(const QString& s, const char* name = "body") {
  auto* l = new QLabel(s);
  l->setTextFormat(Qt::PlainText);
  l->setObjectName(name);
  return l;
}

inline QIcon symbol(int index, QColor color) {
  QPixmap pix(72, 72);
  pix.fill(Qt::transparent);
  QPainter p(&pix);
  p.scale(3, 3);
  p.setRenderHint(QPainter::Antialiasing);
  p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
  switch (index) {
    case 0:
      for (int x : {3, 14})
        for (int y : {3, 14}) p.drawRoundedRect(x, y, 7, 7, 1, 1);
      break;
    case 1:
      p.drawRoundedRect(2, 6, 18, 12, 2, 2);
      p.drawLine(22, 10, 22, 14);
      p.fillRect(5, 9, 10, 6, color);
      break;
    case 2:
      p.drawRoundedRect(2, 5, 20, 14, 2, 2);
      for (int x : {6, 10, 14, 18})
        for (int y : {9, 12}) p.drawPoint(x, y);
      p.drawLine(8, 15, 16, 15);
      break;
    case 3:
      p.drawEllipse(3, 3, 18, 18);
      p.drawLine(12, 12, 17, 8);
      p.drawEllipse(11, 11, 2, 2);
      for (int i = 0; i < 8; ++i) {
        p.drawLine(12, 5, 12, 6);
        p.translate(12, 12);
        p.rotate(45);
        p.translate(-12, -12);
      }
      break;
    case 4:
      p.drawArc(3, 3, 18, 18, 30 * 16, 120 * 16);
      p.drawArc(3, 3, 18, 18, 210 * 16, 120 * 16);
      p.drawLine(4, 3, 4, 8);
      p.drawLine(4, 8, 9, 8);
      p.drawLine(15, 16, 20, 16);
      p.drawLine(20, 16, 20, 21);
      break;
    case 5:
      p.drawRoundedRect(2, 4, 20, 16, 3, 3);
      p.drawLine(10, 9, 15, 12);
      p.drawLine(15, 12, 10, 15);
      p.drawLine(10, 15, 10, 9);
      break;
    case 6:
      p.drawLine(12, 3, 12, 15);
      p.drawLine(7, 10, 12, 15);
      p.drawLine(12, 15, 17, 10);
      p.drawLine(4, 16, 4, 20);
      p.drawLine(4, 20, 20, 20);
      p.drawLine(20, 20, 20, 16);
      break;
    case 7:
      for (int i = 0; i < 3; ++i) {
        const int y = 5 + 7 * i, x = i == 1 ? 16 : 8;
        p.drawLine(3, y, x - 3, y);
        p.drawEllipse(x - 2, y - 2, 4, 4);
        p.drawLine(x + 3, y, 21, y);
      }
      break;
    default:
      p.drawEllipse(3, 3, 18, 18);
      p.drawPoint(12, 8);
      p.drawLine(12, 11, 12, 16);
      p.drawLine(11, 11, 12, 11);
  }
  return QIcon(pix);
}

class Toggle final : public QCheckBox {
 public:
  explicit Toggle(const QString& name) {
    setAccessibleName(name);
    setFixedSize(44, 26);
    setCursor(Qt::PointingHandCursor);
  }
  bool hitButton(const QPoint& p) const override { return rect().contains(p); }
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    if (!isEnabled()) p.setOpacity(.35);
    auto fg = palette().color(QPalette::WindowText);
    auto accent = palette().color(QPalette::Highlight);
    p.setPen(QPen(isChecked() ? accent : fg, 1));
    p.setBrush(isChecked() ? QBrush(accent) : QBrush(Qt::NoBrush));
    p.drawRoundedRect(2, 3, 40, 20, 10, 10);
    p.setPen(Qt::NoPen);
    p.setBrush(isChecked() ? palette().color(QPalette::HighlightedText) : fg);
    p.drawEllipse(isChecked() ? 26 : 6, 7, 12, 12);
    if (hasFocus()) {
      p.setPen(accent);
      p.setBrush(Qt::NoBrush);
      p.drawRoundedRect(0, 0, 43, 25, 12, 12);
    }
  }
};

inline QVBoxLayout* column(QWidget* widget = nullptr, int gap = 5) {
  auto* v = new QVBoxLayout(widget);
  v->setContentsMargins(0, 0, 0, 0);
  v->setSpacing(gap);
  return v;
}

struct Card {
  QFrame* box = new QFrame;
  QHBoxLayout* row = new QHBoxLayout(box);
  QLabel *title, *note;
  Card(QVBoxLayout* parent, const QString& text, const QString& hint = {}) {
    box->setObjectName("card");
    row->setContentsMargins(16, 13, 16, 13);
    row->setSpacing(10);
    auto* left = column(nullptr, 3);
    left->addWidget(title = label(text));
    title->setWordWrap(true);
    left->addWidget(note = label(hint, "sub"));
    note->setWordWrap(true);
    note->setVisible(!hint.isEmpty());
    row->addLayout(left, 1);
    parent->addWidget(box);
  }
  void hint(const QString& value) const {
    note->setText(value);
    note->setVisible(!value.isEmpty());
  }
  template <class T>
  T* add(T* widget) const {
    row->addWidget(widget);
    widget->setAccessibleName(title->text());
    return widget;
  }
};

inline void theme(bool dark) {
  QPalette pal;
  QColor text = dark ? "#f4f4f4" : "#202020", bg = dark ? "#202020" : "#f3f3f3";
  QColor panel = dark ? "#2b2b2b" : "#fafafa", card = dark ? "#383838" : "#ffffff";
  QColor accent = dark ? "#4cc2ff" : "#0067c0", contrast = dark ? "#161616" : "#ffffff";
  pal.setColor(QPalette::Window, bg);
  pal.setColor(QPalette::WindowText, text);
  pal.setColor(QPalette::Text, text);
  pal.setColor(QPalette::Base, panel);
  pal.setColor(QPalette::Button, card);
  pal.setColor(QPalette::ButtonText, text);
  pal.setColor(QPalette::Highlight, accent);
  pal.setColor(QPalette::HighlightedText, contrast);
  pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor("#929292"));
  pal.setColor(QPalette::Disabled, QPalette::Text, QColor("#929292"));
  qApp->setPalette(pal);
  qApp->setStyleSheet(QString(R"(
    QWidget {font-size:14px;}
    QFrame#panel, QWidget#page {background:%1; border-radius:6px;}
    QScrollArea {border:0; background:%1;}
    QFrame#card {background:%2; border:1px solid %3; border-radius:5px;}
    QLabel#title {font-size:26px; font-weight:600;}
    QLabel#group {font-size:22px; font-weight:600; padding:16px 0 12px;}
    QLabel#sensorTitle,QFrame#card QLabel#body {font-size:15px; font-weight:600;}
    QLabel#sub {font-size:13px; color:%4;}
    QLabel#status {font-size:12px; color:%5;}
    QToolButton {border:0; border-radius:4px; background:transparent; font-size:12px;}
    QToolButton:hover {background:%2;}
    QToolButton:checked {background:%2; color:%5; border-left:4px solid %5; padding-right:4px;}
    QToolButton:focus,QPushButton:focus,QLineEdit:focus {border:1px solid %5;}
    QPushButton,QComboBox,QSpinBox,QLineEdit {min-height:24px; padding:3px 9px;
      background:%1; border:1px solid %3; border-radius:4px;}
    QPushButton:hover,QComboBox:hover {border-color:%4;}
    QPushButton:pressed {background:%3;}
    QPushButton#primary:enabled {background:%5; color:%6; border-color:%5;}
    QComboBox QAbstractItemView {selection-background-color:%5; selection-color:%6;}
    QProgressBar {background:%3; border-radius:3px; height:6px;}
    QProgressBar::chunk {background:%5; border-radius:3px;}
  )")
                          .arg(panel.name(), card.name(), dark ? "#414141" : "#e2e2e2",
                               dark ? "#c6c6c6" : "#616161", accent.name(), contrast.name()));
}
}  // namespace ui
