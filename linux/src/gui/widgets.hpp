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
#include <QDir>
#include <QFile>
#include <QProxyStyle>
#include <QStyleOptionComplex>
#include <QStyleOptionComboBox>
#include <QStyleOptionSpinBox>
#include <QSlider>
#include <QSpinBox>
#include <QStyleOptionSlider>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QPointer>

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
    case 0: {  // Home outline
      QPainterPath home;
      home.moveTo(3, 11); home.lineTo(12, 3); home.lineTo(21, 11);
      home.moveTo(5, 9.5); home.lineTo(5, 20); home.lineTo(9.5, 20);
      home.lineTo(9.5, 14); home.lineTo(14.5, 14); home.lineTo(14.5, 20);
      home.lineTo(19, 20); home.lineTo(19, 9.5);
      p.drawPath(home);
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
    case 27: {  // crescent moon (overnight battery charging)
      QPainterPath moon;
      moon.arcMoveTo(3, 3, 18, 18, 45);
      moon.arcTo(3, 3, 18, 18, 45, 250);
      moon.arcTo(8, 2, 14, 14, 240, -180);
      moon.closeSubpath();
      p.drawPath(moon);
      break;
    }
    case 28:  // battery-plug (battery mode)
      p.drawRoundedRect(2, 6, 15, 12, 2, 2);
      p.drawLine(17, 10, 17, 14);
      p.drawLine(19, 9, 22, 9);
      p.drawLine(19, 15, 22, 15);
      p.drawLine(6, 12, 12, 12);
      p.drawLine(9, 9, 9, 15);
      break;
    case 29: {  // leaf (hybrid / eco GPU working mode)
      QPainterPath leaf;
      leaf.moveTo(5, 19);
      leaf.quadTo(4, 7, 19, 5);
      leaf.quadTo(17, 19, 5, 19);
      leaf.closeSubpath();
      p.drawPath(leaf);
      p.drawLine(5, 19, 14, 10);
      break;
    }
    case 30:  // GPU card chip (discrete GPU)
      p.drawRoundedRect(3, 6, 18, 12, 2, 2);
      p.drawEllipse(6, 9, 6, 6);
      p.drawLine(14.5, 9.5, 18.5, 9.5);
      p.drawLine(14.5, 12, 18.5, 12);
      p.drawLine(14.5, 14.5, 18.5, 14.5);
      p.drawLine(6, 18, 6, 20.5);
      p.drawLine(10, 18, 10, 20.5);
      break;
    case 31:  // chip + lightning (GPU overclock)
      p.drawRoundedRect(4, 4, 16, 16, 3, 3);
      p.drawPolyline(QPolygon() << QPoint(13, 7) << QPoint(9.5, 12.5) << QPoint(12.5, 12.5)
                                << QPoint(11, 17) << QPoint(14.5, 11.5) << QPoint(11.5, 11.5) << QPoint(13, 7));
      p.drawLine(8, 2, 8, 4); p.drawLine(16, 2, 16, 4);
      p.drawLine(8, 20, 8, 22); p.drawLine(16, 20, 16, 22);
      break;
    case 32:  // eye (sensors visibility)
      p.drawArc(2, 6, 20, 12, 0, 180 * 16);
      p.drawArc(2, 6, 20, 12, 180 * 16, 180 * 16);
      p.drawEllipse(9.5, 9.5, 5, 5);
      break;
    case 33:  // app grid (app behavior)
      p.drawRoundedRect(3, 3, 7, 7, 1.5, 1.5);
      p.drawRoundedRect(14, 3, 7, 7, 1.5, 1.5);
      p.drawRoundedRect(3, 14, 7, 7, 1.5, 1.5);
      p.drawRoundedRect(14, 14, 7, 7, 1.5, 1.5);
      break;
    case 34:  // shield (software control)
      p.drawPolyline(QPolygon() << QPoint(12, 3) << QPoint(20, 6) << QPoint(20, 12)
                                << QPoint(12, 21) << QPoint(4, 12) << QPoint(4, 6) << QPoint(12, 3));
      p.drawPolyline(QPolygon() << QPoint(8.5, 12) << QPoint(11, 14.5) << QPoint(15.5, 9.5));
      break;
    case 35:  // plug (integrations)
      p.drawLine(9, 3, 9, 8); p.drawLine(15, 3, 15, 8);
      p.drawRoundedRect(6, 8, 12, 6, 3, 3);
      p.drawLine(12, 14, 12, 21);
      break;
    case 36:  // rounded sparkle / backdrop effect
      p.drawRoundedRect(3, 4, 18, 16, 3, 3);
      p.drawLine(8, 12, 16, 12);
      p.drawLine(12, 8, 12, 16);
      break;
    case 37:  // repeat arrows (macro)
      p.drawArc(4, 5, 16, 14, 20 * 16, 140 * 16);
      p.drawArc(4, 5, 16, 14, 200 * 16, 140 * 16);
      p.drawPolyline(QPolygon() << QPoint(17, 5) << QPoint(20, 8) << QPoint(16, 9.5));
      p.drawPolyline(QPolygon() << QPoint(7, 19) << QPoint(4, 16) << QPoint(8, 14.5));
      break;
    case 38:  // clock (ignore delays)
      p.drawEllipse(3, 3, 18, 18);
      p.drawLine(12, 7, 12, 12);
      p.drawLine(12, 12, 16, 14.5);
      break;
    case 39:  // interrupt arrow-bar (macro)
      p.drawLine(4, 12, 15, 12);
      p.drawPolyline(QPolygon() << QPoint(11, 8) << QPoint(15, 12) << QPoint(11, 16));
      p.drawLine(19, 6, 19, 18);
      break;
    case 40:  // minimize to tray
      p.drawRoundedRect(3, 4, 18, 14, 2, 2);
      p.drawLine(8, 8, 12, 12);
      p.drawLine(12, 12, 16, 8);
      p.drawLine(12, 5, 12, 12);
      p.drawLine(6, 20, 18, 20);
      break;
    case 41:  // minimize on close
      p.drawRoundedRect(3, 4, 18, 16, 2, 2);
      p.drawLine(9, 9, 15, 15);
      p.drawLine(15, 9, 9, 15);
      break;
    case 42:  // pin to top
      p.drawLine(12, 14, 12, 21);
      p.drawPolyline(QPolygon() << QPoint(8, 4) << QPoint(16, 4) << QPoint(15, 10)
                                << QPoint(18, 14) << QPoint(6, 14) << QPoint(9, 10) << QPoint(8, 4));
      break;
    case 43:  // compact mode
      p.drawLine(4, 8, 4, 4); p.drawLine(4, 4, 8, 4);
      p.drawLine(20, 8, 20, 4); p.drawLine(20, 4, 16, 4);
      p.drawLine(4, 16, 4, 20); p.drawLine(4, 20, 8, 20);
      p.drawLine(20, 16, 20, 20); p.drawLine(20, 20, 16, 20);
      p.drawRoundedRect(8, 8, 8, 8, 1.5, 1.5);
      break;
    case 44:  // log document
      p.drawRoundedRect(5, 3, 14, 18, 2, 2);
      p.drawLine(8, 8, 16, 8);
      p.drawLine(8, 12, 16, 12);
      p.drawLine(8, 16, 13, 16);
      break;
    case 45:  // terminal >_
      p.drawRoundedRect(3, 4, 18, 16, 2, 2);
      p.drawPolyline(QPolygon() << QPoint(7, 9) << QPoint(11, 12) << QPoint(7, 15));
      p.drawLine(13, 15, 17, 15);
      break;
    case 46:  // 8-ray sun
      p.drawEllipse(8, 8, 8, 8);
      for (int i = 0; i < 8; ++i) {
        p.save();
        p.translate(12, 12);
        p.rotate(i * 45);
        p.drawLine(0, -9.5, 0, -6.5);
        p.restore();
      }
      break;
    case 47:  // magnifying glass
      p.drawEllipse(4, 4, 12, 12);
      p.drawLine(14.5, 14.5, 20, 20);
      break;
    case 48:  // folder
      p.drawPolyline(QPolygon() << QPoint(3, 7) << QPoint(9, 7) << QPoint(11, 9)
                                << QPoint(21, 9) << QPoint(21, 19) << QPoint(3, 19) << QPoint(3, 7));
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
  explicit Glyph(int id) : index(id) { setFixedSize(24,24); }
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
    const bool isDark = fg.lightness() > 128;
    const QRectF pill = QRectF(rect()).adjusted(4, 2, -4, -2);
    if (active || hover) {
      QColor bg = active ? (isDark ? QColor("#353535") : QColor("#ffffff"))
                         : (isDark ? QColor(255, 255, 255, 14) : QColor(0, 0, 0, 10));
      p.setBrush(bg);
      p.setPen(active ? QPen(isDark ? QColor("#454545") : QColor("#dcdcdc"), 1) : Qt::NoPen);
      p.drawRoundedRect(pill, 6, 6);
    }
    if (active) {
      p.setPen(Qt::NoPen);
      p.setBrush(accent);
      const qreal barH = qMin<qreal>(24.0, pill.height() * 0.44);
      p.drawRoundedRect(QRectF(pill.left() + 1, pill.center().y() - barH / 2.0, 3.5, barH), 2, 2);
      symbol(index, accent).paint(&p, QRect(width() / 2 - 13, height() / 2 - 13, 26, 26));
      return;
    }
    const bool caption = height() >= 52;
    const int y = height() / 2 - (caption ? 20 : 12);
    symbol(index, fg).paint(&p, QRect(width() / 2 - 12, y, 24, 24));
    if (caption) {
      auto f = p.font();
      f.setPointSize(9);
      f.setWeight(QFont::Normal);
      p.setFont(f);
      p.setPen(fg);
      p.drawText(QRect(1, y + 26, width() - 2, 17), Qt::AlignCenter, text());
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
  QVBoxLayout* textCol = nullptr;
  QLabel *title, *note;
  QLabel* extra = nullptr;
  Card(QVBoxLayout* parent, const QString& text, const QString& hint = {}) {
    box->setObjectName("card");
    row->setContentsMargins(19, 15, 19, 15);
    row->setSpacing(9);
    box->setMinimumHeight(84);
    textCol = column(nullptr, 3);
    textCol->addWidget(title = label(text, "cardTitle"));
    title->setWordWrap(true);
    textCol->addWidget(note = label(hint, "sub"));
    note->setWordWrap(true);
    note->setVisible(!hint.isEmpty());
    row->addLayout(textCol, 1);
    parent->addWidget(box);
  }
  void icon(int id) const {
    row->insertWidget(0, new Glyph(id));
    row->insertSpacing(1, 6);
  }
  void hint(const QString& value) const {
    note->setText(value);
    note->setVisible(!value.isEmpty());
  }
  void callout(const QString& value, bool warn = false) {
    if (!extra) {
      extra = label(value, warn ? "calloutWarn" : "calloutInfo");
      extra->setWordWrap(true);
      textCol->addWidget(extra);
    } else {
      extra->setObjectName(warn ? "calloutWarn" : "calloutInfo");
      extra->setText(value);
    }
    extra->setVisible(!value.isEmpty());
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

// Antialiased vector chevron for QComboBox so Qt never renders a solid box arrow.
class ChevronStyle final : public QProxyStyle {
 public:
  using QProxyStyle::QProxyStyle;
  void drawComplexControl(ComplexControl cc, const QStyleOptionComplex* opt, QPainter* p,
                          const QWidget* w) const override {
    if (cc == CC_ComboBox) {
      if (const auto* cb = qstyleoption_cast<const QStyleOptionComboBox*>(opt)) {
        QStyleOptionComboBox copy = *cb;
        QProxyStyle::drawComplexControl(cc, &copy, p, w);
        const QRect arrowRect = subControlRect(CC_ComboBox, &copy, SC_ComboBoxArrow, w);
        if (!arrowRect.isEmpty()) {
          QStyleOption arrowOpt;
          arrowOpt.initFrom(w);
          arrowOpt.rect = arrowRect.adjusted(0, 0, -4, 0);
          arrowOpt.state = cb->state;
          drawPrimitive(PE_IndicatorArrowDown, &arrowOpt, p, w);
        }
        return;
      }
    }
    QProxyStyle::drawComplexControl(cc, opt, p, w);
  }
  void drawPrimitive(PrimitiveElement elem, const QStyleOption* opt, QPainter* p,
                     const QWidget* w) const override {
    if (elem == PE_IndicatorArrowDown || elem == PE_IndicatorArrowUp) {
      if (w && qobject_cast<const QComboBox*>(w)) {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        QColor col = opt->palette.color(QPalette::WindowText);
        if (!(opt->state & State_Enabled)) col.setAlpha(95);
        p->setPen(QPen(col, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p->setBrush(Qt::NoBrush);
        const QPointF c = QRectF(opt->rect).center();
        const qreal dx = 4.2, dy = elem == PE_IndicatorArrowDown ? 2.2 : -2.2;
        QPainterPath path;
        path.moveTo(c.x() - dx, c.y() - dy);
        path.lineTo(c.x(), c.y() + dy);
        path.lineTo(c.x() + dx, c.y() - dy);
        p->drawPath(path);
        p->restore();
        return;
      }
      if (qobject_cast<const QToolButton*>(w)) {
        p->save();
        p->setRenderHint(QPainter::Antialiasing, true);
        QColor col = opt->palette.color(QPalette::WindowText);
        if (!(opt->state & State_Enabled)) col.setAlpha(95);
        p->setPen(QPen(col, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        const QPointF c = QRectF(opt->rect).center();
        const qreal dx = 4.0, dy = elem == PE_IndicatorArrowDown ? 2.2 : -2.2;
        QPainterPath path;
        path.moveTo(c.x() - dx, c.y() - dy);
        path.lineTo(c.x(), c.y() + dy);
        path.lineTo(c.x() + dx, c.y() - dy);
        p->drawPath(path);
        p->restore();
        return;
      }
    }
    QProxyStyle::drawPrimitive(elem, opt, p, w);
  }
};

inline QString chevronAsset(bool dark, bool disabled = false) {
  const QColor stroke(disabled ? (dark ? "#6f6f6f" : "#9c9c9c")
                               : (dark ? "#d8d8d8" : "#404040"));
  const QString path = QDir::tempPath() + QString("/llt-chevron-%1%2.png")
                                              .arg(dark ? "dark" : "light", disabled ? "-off" : "");
  if (!QFile::exists(path)) {
    QImage img(36, 36, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(stroke, 4.2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath chevron;
    chevron.moveTo(7.5, 13.0);
    chevron.lineTo(18.0, 23.5);
    chevron.lineTo(28.5, 13.0);
    p.drawPath(chevron);
    p.end();
    img.save(path, "PNG");
  }
  return QDir::fromNativeSeparators(path);
}

inline QString checkmarkAsset(const QColor& stroke) {
  const QString path = QDir::tempPath() + QString("/llt-check-%1.png").arg(stroke.name().mid(1));
  if (!QFile::exists(path)) {
    QImage img(28, 28, QImage::Format_ARGB32_Premultiplied);
    img.fill(Qt::transparent);
    QPainter p(&img);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(stroke, 3.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath mark;
    mark.moveTo(6.0, 14.5);
    mark.lineTo(11.5, 20.0);
    mark.lineTo(22.0, 8.5);
    p.drawPath(mark);
    p.end();
    img.save(path, "PNG");
  }
  return QDir::fromNativeSeparators(path);
}

inline void applyShortcutPlaceholder(QKeySequenceEdit* key) {
  if (!key) return;
  if (auto* edit = key->findChild<QLineEdit*>()) {
    edit->setPlaceholderText("按下快捷键");
  }
}

class TickedSlider final : public QSlider {
 public:
  explicit TickedSlider(Qt::Orientation o, QWidget* parent = nullptr) : QSlider(o, parent) {}
 protected:
  void paintEvent(QPaintEvent* ev) override {
    QSlider::paintEvent(ev);
    if (orientation() != Qt::Horizontal || tickPosition() == NoTicks) return;
    const int minVal = minimum();
    const int maxVal = maximum();
    if (maxVal <= minVal) return;
    QStyleOptionSlider opt;
    initStyleOption(&opt);
    const QRect groove = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderGroove, this);
    const QRect handle = style()->subControlRect(QStyle::CC_Slider, &opt, QStyle::SC_SliderHandle, this);
    const int left = groove.left() + handle.width() / 2;
    const int right = groove.right() - handle.width() / 2;
    const int span = std::max(1, right - left);
    const int yTop = groove.bottom() + 6;
    const int steps = tickInterval() > 0 ? std::min(12, std::max(2, (maxVal - minVal) / tickInterval())) : 10;
    const bool isDark = palette().color(QPalette::WindowText).lightness() > 128;
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setPen(QPen(QColor(isDark ? "#808080" : "#8a8a8a"), 1.2, Qt::SolidLine, Qt::RoundCap));
    for (int i = 0; i <= steps; ++i) {
      const qreal x = left + (span * qreal(i)) / qreal(steps);
      p.drawLine(QPointF(x, yTop), QPointF(x, yTop + 4.0));
    }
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
    QLabel#calloutInfo {font-size:13px; color:%11;}
    QLabel#calloutWarn {font-size:13px; color:%12;}
    QLabel#status {font-size:12px; color:%5;}
    QToolButton {border:0; border-radius:4px; background:transparent; font-size:12px;}
    QToolButton:hover {background:%2;}
    QToolButton:checked {background:%2; color:%5; border-left:4px solid %5; padding-right:4px;}
    QToolButton:focus,QPushButton:focus,QLineEdit:focus {border:1px solid %5;}
    QFrame#card QComboBox, QFrame#card QPushButton, QFrame#card QSpinBox, QFrame#card QLineEdit, QFrame#card QTimeEdit {min-height:28px;}
    QPushButton,QComboBox,QSpinBox,QLineEdit,QTimeEdit {min-height:26px; padding:4px 11px;
      background:%7; border:1px solid %3; border-radius:4px;}
    QTimeEdit::up-button, QTimeEdit::down-button {width:0; height:0; border:0; background:transparent;}
    QTimeEdit::up-arrow, QTimeEdit::down-arrow {image:none; width:0; height:0;}
    QPushButton:hover,QComboBox:hover,QTimeEdit:hover {border-color:%4;}
    QPushButton:pressed {background:%3;}
    QPushButton#primary:enabled {background:%5; color:%6; border-color:%5;}
    QComboBox QAbstractItemView {selection-background-color:%5; selection-color:%6;}
    QComboBox {padding:6px 30px 6px 12px; font-size:15px;}
    QComboBox::drop-down {subcontrol-origin:padding; subcontrol-position:center right; width:24px; margin-right:4px; border:0; background:transparent;}
    QComboBox::down-arrow {image:url(%9); width:12px; height:12px;}
    QComboBox::down-arrow:disabled {image:url(%10); width:12px; height:12px;}
    QSpinBox::up-button, QSpinBox::down-button {width:0; height:0; border:0; background:transparent;}
    QSpinBox::up-arrow, QSpinBox::down-arrow {image:none; width:0; height:0;}
    QScrollBar:vertical {background:transparent; width:6px; margin:2px 0;}
    QScrollBar::handle:vertical {background:%8; min-height:36px; border-radius:3px;}
    QScrollBar::handle:vertical:hover {background:%4;}
    QScrollBar::add-line:vertical,QScrollBar::sub-line:vertical {height:0; border:0;}
    QScrollBar::add-page:vertical,QScrollBar::sub-page:vertical {background:transparent;}
    QProgressBar {background:%3; border-radius:3px; height:6px;}
    QProgressBar::chunk {background:%5; border-radius:3px;}
    QCheckBox::indicator {width:18px; height:18px; border-radius:4px; border:1px solid %4; background:transparent;}
    QCheckBox::indicator:checked {background:%5; border-color:%5; image:url(%13);}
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
                               dark ? "#dedede" : "#616161", accent.name(), contrast.name(),
                               dark ? "#454545" : "#f8f8f8", dark ? "rgba(255,255,255,0.16)" : "rgba(0,0,0,0.18)",
                               chevronAsset(dark, false), chevronAsset(dark, true),
                               dark ? "#4cc2ff" : "#005fb8", dark ? "#f7b93e" : "#9d5d00",
                               checkmarkAsset(contrast));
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
