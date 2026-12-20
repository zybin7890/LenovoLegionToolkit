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
#include <QGraphicsBlurEffect>
#include <QEvent>
#include <QPainterPath>
#include <QComboBox>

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
    case 0: {
      QPainterPath home;
      home.moveTo(2,11); home.lineTo(12,2); home.lineTo(22,11);
      home.lineTo(21,11); home.lineTo(21,21); home.lineTo(15,21);
      home.lineTo(15,14); home.lineTo(9,14); home.lineTo(9,21);
      home.lineTo(3,21); home.lineTo(3,11); home.closeSubpath();
      p.fillPath(home,color);
      break;
    }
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
      p.translate(12,12);
      p.drawEllipse(-8,-8,16,16);
      p.drawEllipse(-3,-3,6,6);
      p.setPen(QPen(color,3,Qt::SolidLine,Qt::FlatCap));
      for (int i=0;i<8;++i) { p.drawLine(0,8,0,11); p.rotate(45); }
      break;
    case 9:
      p.drawRoundedRect(5,9,14,13,2,2); p.drawRect(8,2,8,7);
      p.drawPoint(10,5); p.drawPoint(14,5);
      break;
    case 10:
      p.drawRoundedRect(5,5,14,14,2,2); p.drawRect(9,9,6,6);
      for (int i : {8,12,16}) {
        p.drawLine(i,2,i,5); p.drawLine(i,19,i,22);
        p.drawLine(2,i,5,i); p.drawLine(19,i,16,i);
      }
      break;
    case 11:
      p.drawRoundedRect(2,4,20,13,2,2); p.drawLine(12,17,12,21); p.drawLine(7,21,17,21);
      break;
    case 12:
      p.drawRoundedRect(2,4,20,16,2,2); p.drawLine(2,15,22,15); p.drawLine(12,15,12,20);
      break;
    case 13:
      p.drawRoundedRect(3,9,18,12,2,2); p.drawArc(7,2,10,14,0,180*16);
      p.drawLine(12,14,12,16);
      break;
    case 14:
      p.drawRoundedRect(2,6,20,15,2,2); p.drawEllipse(8,9,8,8);
      p.drawLine(8,3,16,3);
      break;
    case 15:
      p.drawArc(3,3,18,18,125*16,290*16); p.drawLine(12,2,12,11);
      break;
    case 16:
      for (int y : {5,12,19}) { p.drawPoint(3,y); p.drawLine(8,y,21,y); }
      break;
    case 17:
      p.drawLine(13,2,5,13); p.drawLine(5,13,11,13); p.drawLine(11,13,10,22);
      p.drawLine(10,22,19,10); p.drawLine(19,10,13,10); p.drawLine(13,10,13,2);
      break;
    case 18:
      p.drawEllipse(2,2,20,20);
      p.setBrush(color);
      p.drawPie(2,2,20,20,90*16,180*16);
      break;
    case 19:
      p.drawRoundedRect(2,3,20,18,3,3); p.drawEllipse(6,7,3,3);
      p.drawPolyline(QPolygon() << QPoint(3,18) << QPoint(9,13) << QPoint(12,16) << QPoint(17,10) << QPoint(22,15));
      break;
    case 20:
      p.drawEllipse(2,2,20,20);
      for (auto point : {QPoint(7,10),QPoint(11,6),QPoint(16,8),QPoint(17,14)})
        p.drawEllipse(point,1,1);
      p.drawEllipse(8,14,4,4);
      break;
    case 21:  // bell (notifications)
      p.drawArc(6, 3, 12, 12, 0, 180 * 16);
      p.drawLine(6, 9, 4, 17);
      p.drawLine(18, 9, 20, 17);
      p.drawLine(4, 17, 20, 17);
      p.drawArc(10, 17, 4, 4, 180 * 16, 180 * 16);
      break;
    case 22:  // gamepad (game detection)
      p.drawRoundedRect(2, 7, 20, 11, 5, 5);
      p.drawLine(7, 10, 7, 15);
      p.drawLine(4.5, 12.5, 9.5, 12.5);
      p.drawPoint(16, 11);
      p.drawPoint(18, 13);
      break;
    case 23:  // globe (language)
      p.drawEllipse(3, 3, 18, 18);
      p.drawEllipse(8, 3, 8, 18);
      p.drawLine(3, 12, 21, 12);
      p.drawLine(5, 7, 19, 7);
      p.drawLine(5, 17, 19, 17);
      break;
    case 24:  // grip (6 dots)
      for (int y : {7, 12, 17}) {
        p.drawPoint(9, y);
        p.drawPoint(15, y);
      }
      break;
    case 25:  // rocket / automation pipeline
      p.drawLine(14, 3, 21, 10);
      p.drawPolyline(QPolygon() << QPoint(14, 3) << QPoint(7, 10) << QPoint(14, 17) << QPoint(21, 10));
      p.drawLine(7, 10, 4, 10);
      p.drawLine(14, 17, 14, 20);
      p.drawLine(6, 18, 3, 21);
      p.drawEllipse(12, 9, 3, 3);
      break;
    case 26:  // play triangle (quick action)
      p.drawPolygon(QPolygon() << QPoint(7, 4) << QPoint(19, 12) << QPoint(7, 20));
      break;
    default:
      p.drawEllipse(3, 3, 18, 18);
      p.drawPoint(12, 8);
      p.drawLine(12, 11, 12, 16);
      p.drawLine(11, 11, 12, 11);
  }
  return QIcon(pix);
}

class Glyph final : public QWidget {
  int index;
 public:
  explicit Glyph(int id) : index(id) { setFixedSize(26,26); }
  void paintEvent(QPaintEvent*) override {
    QPainter painter(this);
    symbol(index,palette().color(QPalette::WindowText)).paint(&painter,rect());
  }
};

class RailButton final : public QToolButton {
 public:
  int index;
  explicit RailButton(int i) : index(i) {}
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const bool active = isChecked();
    const bool hover = underMouse() || hasFocus();
    const QColor accent = palette().color(QPalette::Highlight);
    const QColor fg = palette().color(QPalette::WindowText);
    const QColor tint = active ? accent : fg;
    const QRectF pill = QRectF(rect()).adjusted(3, 2, -3, -2);
    p.setPen(Qt::NoPen);
    if (active || hover) {
      QColor bg = palette().color(QPalette::Button);
      bg.setAlpha(active ? 235 : 150);
      p.setBrush(bg);
      p.drawRoundedRect(pill, 6, 6);
    }
    if (active) {
      p.setBrush(accent);
      const qreal barH = qMin<qreal>(26.0, pill.height() * 0.48);
      p.drawRoundedRect(QRectF(pill.left() + 1, pill.center().y() - barH / 2.0, 3.5, barH), 2, 2);
    }
    const bool caption = index && height() >= 54;
    const int y = height() / 2 - (caption ? 22 : 12);
    symbol(index, active ? accent : fg).paint(&p, QRect(width() / 2 - 12, y, 24, 24));
    if (caption) {
      auto f = p.font();
      f.setPointSize(9);
      f.setWeight(active ? QFont::DemiBold : QFont::Normal);
      p.setFont(f);
      p.setPen(active ? tint : fg);
      p.drawText(QRect(2, y + 27, width() - 4, 18), Qt::AlignCenter, text());
    }
  }
};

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
    row->setContentsMargins(19, 15, 19, 15);
    row->setSpacing(9);
    box->setMinimumHeight(84);
    auto* left = column(nullptr, 3);
    left->addWidget(title = label(text, "cardTitle"));
    title->setWordWrap(true);
    left->addWidget(note = label(hint, "sub"));
    note->setWordWrap(true);
    note->setVisible(!hint.isEmpty());
    row->addLayout(left, 1);
    parent->addWidget(box);
  }
  void icon(int id) const {
    row->insertWidget(0, new Glyph(id));
    row->insertSpacing(1, 1);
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

class Wallpaper final : public QWidget {
 public:
  QPixmap image;
  int dim = 65, stretch = 0;
  QGraphicsBlurEffect* blur = new QGraphicsBlurEffect(this);
  explicit Wallpaper(QWidget* parent) : QWidget(parent) {
    setAttribute(Qt::WA_TransparentForMouseEvents);
    setGraphicsEffect(blur);
    parent->installEventFilter(this);
  }
  bool eventFilter(QObject* watched, QEvent* event) override {
    if (event->type() == QEvent::Resize) setGeometry(parentWidget()->rect());
    return QWidget::eventFilter(watched,event);
  }
  void paintEvent(QPaintEvent*) override {
    if (image.isNull()) return;
    QPainter p(this);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    QSize target = image.size().scaled(size(), stretch == 0 ? Qt::KeepAspectRatioByExpanding :
                                              stretch == 1 ? Qt::KeepAspectRatio : Qt::IgnoreAspectRatio);
    QRect dest(QPoint(),target);
    dest.moveCenter(rect().center());
    p.setOpacity(1.0-dim/100.0);
    p.drawPixmap(dest,image);
  }
};

inline void theme(bool dark, QColor accent = {}, bool wallpaper = false, bool compact = false) {
  QPalette pal;
  QColor text = dark ? "#f4f4f4" : "#202020", bg = dark ? "#202020" : "#f3f3f3";
  QColor panel = dark ? "#2b2b2b" : "#fafafa", card = dark ? "#383838" : "#ffffff";
  if (!accent.isValid()) accent = dark ? "#4cc2ff" : "#0067c0";
  QColor contrast = qGray(accent.rgb()) > 135 ? "#161616" : "#ffffff";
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
  auto css = QString(R"(
    QWidget {font-size:14px;}
    QFrame#panel, QWidget#page {background:%1; border-radius:6px;}
    QScrollArea {border:0; background:%1;}
    QFrame#card {background:%2; border:1px solid %3; border-radius:5px;}
    QLabel#title {font-size:26px; font-weight:600;}
    QLabel#group {font-size:25px; font-weight:600; padding:18px 0 14px;}
    QLabel#sensorTitle,QLabel#cardTitle {font-size:16px; font-weight:600;}
    QLabel#sub {font-size:14px; color:%4;}
    QLabel#status {font-size:12px; color:%5;}
    QToolButton {border:0; border-radius:4px; background:transparent; font-size:12px;}
    QToolButton:hover {background:%2;}
    QToolButton:checked {background:%2; color:%5; border-left:4px solid %5; padding-right:4px;}
    QToolButton:focus,QPushButton:focus,QLineEdit:focus {border:1px solid %5;}
    QPushButton,QComboBox,QSpinBox,QLineEdit {min-height:26px; padding:4px 11px;
      background:%7; border:1px solid %3; border-radius:4px;}
    QPushButton:hover,QComboBox:hover {border-color:%4;}
    QPushButton:pressed {background:%3;}
    QPushButton#primary:enabled {background:%5; color:%6; border-color:%5;}
    QComboBox QAbstractItemView {selection-background-color:%5; selection-color:%6;}
    QComboBox {padding:6px 28px 6px 12px; font-size:15px;}
    QComboBox::drop-down {subcontrol-origin:padding; subcontrol-position:center right; width:22px; border:0; background:transparent;}
    QComboBox::down-arrow {width:0; height:0; border-left:4px solid transparent; border-right:4px solid transparent; border-top:5px solid %4; margin-right:6px;}
    QComboBox::down-arrow:disabled {border-top-color:#777777;}
    QScrollBar:vertical {background:transparent; width:8px; margin:0;}
    QScrollBar::handle:vertical {background:%3; min-height:32px; border-radius:3px;}
    QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical {height:0;}
    QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical {background:transparent;}
    QProgressBar {background:%3; border-radius:3px; height:6px;}
    QProgressBar::chunk {background:%5; border-radius:3px;}
    QCheckBox::indicator {width:18px; height:18px; border-radius:4px; border:1px solid %4; background:transparent;}
    QCheckBox::indicator:checked {background:%5; border-color:%5;}
    QSlider::groove:horizontal {height:4px; background:%3; border-radius:2px;}
    QSlider::sub-page:horizontal {height:4px; background:%5; border-radius:2px;}
    QSlider::handle:horizontal {width:16px; height:16px; margin:-6px 0; background:%5; border:2px solid %2; border-radius:8px;}
    QSlider::handle:horizontal:hover {border-color:%6;}
    QDialog {background:%1;}
    QTabWidget::pane {border:1px solid %3; border-radius:5px; background:%1;}
    QTabBar::tab {padding:6px 14px; background:transparent; border-bottom:2px solid transparent;}
    QTabBar::tab:selected {border-bottom:2px solid %5; color:%5;}
    QListWidget, QTreeWidget, QTableWidget {background:%2; border:1px solid %3; border-radius:4px;}
    QPushButton#primary:hover {background:%5; border-color:%6;}
    QPushButton#danger:enabled {background:transparent; border-color:#c64545; color:#ef7d7d;}
    QPushButton#danger:hover:enabled {background:#c64545; color:#ffffff;}
  )")
                          .arg(panel.name(), card.name(), dark ? "#414141" : "#e2e2e2",
                               dark ? "#dedede" : "#616161", accent.name(), contrast.name(), dark ? "#454545" : "#f8f8f8");
  if (wallpaper) {
    css += "QWidget#page,QScrollArea#pageScroll,QWidget#pageViewport{background:transparent;}";
    css += dark ? "QFrame#card{background:rgba(56,56,56,214);}" :
                  "QFrame#card{background:rgba(255,255,255,220);}";
  }
  if (compact)
    css += "QLabel#group{font-size:20px;padding:8px 0 6px;} QLabel#cardTitle{font-size:14px;}"
           "QLabel#sub{font-size:12px;} QPushButton,QComboBox,QSpinBox,QLineEdit{min-height:22px;padding:2px 8px;}";
  qApp->setStyleSheet(css);
}
}  // namespace ui
