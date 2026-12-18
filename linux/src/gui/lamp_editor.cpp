#include "widgets.hpp"
#include <QColorDialog>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QGridLayout>
#include <QJsonDocument>
#include <QMouseEvent>
#include <QSaveFile>
#include <QSettings>
#include <QSlider>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <bitset>
#include <cmath>
#include "lamp_device.hpp"

namespace {
struct Key {
  int id, x, y, w, h;
  const char* name;
};
// LampArrayKeyboardControl.xaml, in original canvas coordinates.
constexpr Key keys[] = {
    {0, 0, 16, 40, 20, "Esc"},     {1, 41, 16, 34, 20, "F1"},      {2, 76, 16, 34, 20, "F2"},
    {3, 111, 16, 34, 20, "F3"},    {4, 146, 16, 34, 20, "F4"},     {5, 181, 16, 34, 20, "F5"},
    {6, 216, 16, 34, 20, "F6"},    {7, 251, 16, 34, 20, "F7"},     {8, 286, 16, 34, 20, "F8"},
    {9, 321, 16, 34, 20, "F9"},    {10, 356, 16, 34, 20, "F10"},   {11, 391, 16, 34, 20, "F11"},
    {12, 426, 16, 34, 20, "F12"},  {13, 461, 16, 34, 20, "Prt"},   {14, 496, 16, 34, 20, "Ins"},
    {15, 531, 16, 39, 20, "Del"},  {16, 580, 16, 36, 20, "⏯"},     {17, 618, 16, 36, 20, "⏹"},
    {18, 656, 16, 36, 20, "⏮"},    {19, 694, 16, 36, 20, "⏭"},     {20, 0, 46, 36, 36, "~"},
    {21, 38, 46, 36, 36, "1"},     {22, 76, 46, 36, 36, "2"},      {23, 114, 46, 36, 36, "3"},
    {24, 152, 46, 36, 36, "4"},    {25, 190, 46, 36, 36, "5"},     {26, 228, 46, 36, 36, "6"},
    {27, 266, 46, 36, 36, "7"},    {28, 304, 46, 36, 36, "8"},     {29, 342, 46, 36, 36, "9"},
    {30, 380, 46, 36, 36, "0"},    {31, 418, 46, 36, 36, "-"},     {32, 456, 46, 36, 36, "="},
    {33, 494, 46, 76, 36, "⌫"},    {34, 580, 46, 36, 36, "Num"},   {35, 618, 46, 36, 36, "/"},
    {36, 656, 46, 36, 36, "*"},    {37, 694, 46, 36, 36, "-"},     {38, 0, 84, 56, 36, "Tab"},
    {39, 58, 84, 36, 36, "Q"},     {40, 96, 84, 36, 36, "W"},      {41, 134, 84, 36, 36, "E"},
    {42, 172, 84, 36, 36, "R"},    {43, 210, 84, 36, 36, "T"},     {44, 248, 84, 36, 36, "Y"},
    {45, 286, 84, 36, 36, "U"},    {46, 324, 84, 36, 36, "I"},     {47, 362, 84, 36, 36, "O"},
    {48, 400, 84, 36, 36, "P"},    {49, 438, 84, 36, 36, "["},     {50, 476, 84, 36, 36, "]"},
    {51, 514, 84, 56, 36, "\\"},   {52, 580, 84, 36, 36, "7"},     {53, 618, 84, 36, 36, "8"},
    {54, 656, 84, 36, 36, "9"},    {71, 694, 84, 36, 74, "+"},     {55, 0, 122, 66, 36, "Caps"},
    {56, 68, 122, 36, 36, "A"},    {57, 106, 122, 36, 36, "S"},    {58, 144, 122, 36, 36, "D"},
    {59, 182, 122, 36, 36, "F"},   {60, 220, 122, 36, 36, "G"},    {61, 258, 122, 36, 36, "H"},
    {62, 296, 122, 36, 36, "J"},   {63, 334, 122, 36, 36, "K"},    {64, 372, 122, 36, 36, "L"},
    {65, 410, 122, 36, 36, ";"},   {66, 448, 122, 36, 36, "'"},    {67, 486, 122, 84, 36, "↵"},
    {68, 580, 122, 36, 36, "4"},   {69, 618, 122, 36, 36, "5"},    {70, 656, 122, 36, 36, "6"},
    {72, 0, 160, 86, 36, "Shift"}, {73, 88, 160, 36, 36, "Z"},     {74, 126, 160, 36, 36, "X"},
    {75, 164, 160, 36, 36, "C"},   {76, 202, 160, 36, 36, "V"},    {77, 240, 160, 36, 36, "B"},
    {78, 278, 160, 36, 36, "N"},   {79, 316, 160, 36, 36, "M"},    {80, 354, 160, 36, 36, ","},
    {81, 392, 160, 36, 36, "."},   {82, 430, 160, 36, 36, "/"},    {83, 468, 160, 102, 36, "Shift"},
    {84, 580, 160, 36, 36, "1"},   {85, 618, 160, 36, 36, "2"},    {86, 656, 160, 36, 36, "3"},
    {97, 694, 160, 36, 74, "↵"},   {87, 0, 198, 46, 36, "Ctrl"},   {88, 48, 198, 36, 36, "Fn"},
    {89, 86, 198, 36, 36, "Win"},  {90, 124, 198, 36, 36, "Alt"},  {91, 162, 198, 228, 36, ""},
    {92, 392, 198, 36, 36, "Alt"}, {93, 430, 198, 36, 36, "Ctrl"}, {94, 504, 198, 36, 36, "↑"},
    {95, 580, 198, 74, 36, "0"},   {96, 656, 198, 36, 36, "."},    {98, 466, 235, 36, 36, "←"},
    {99, 504, 235, 36, 36, "↓"},   {100, 542, 235, 36, 36, "→"},
};
constexpr int ranges[]{0, 101, 243, 299, 311};
using Selection = std::bitset<311>;
struct Style {
  QColor a{"#35a9ff"}, b{"#bb49ff"};
  int effect = 0, speed = 3, direction = 0, brightness = 100;
  bool smooth = true;
};
using Scene = std::array<Style, 311>;

QByteArray encode(const Scene& scene) {
  QJsonArray array;
  for (auto& s : scene)
    array.append(QJsonArray{s.a.name(), s.b.name(), s.effect, s.speed, s.direction, s.brightness, s.smooth});
  return QJsonDocument(array).toJson(QJsonDocument::Compact);
}
bool decode(QByteArray bytes, Scene& result) {
  auto array = QJsonDocument::fromJson(bytes).array();
  if (array.size() != 311) return false;
  Scene parsed;
  int index = 0;
  for (auto value : array) {
    auto a = value.toArray();
    if (a.size() != 7 || !a[6].isBool()) return false;
    Style s{QColor(a[0].toString()), QColor(a[1].toString()), a[2].toInt(-1), a[3].toInt(-1),
            a[4].toInt(-1),          a[5].toInt(-1),          a[6].toBool()};
    if (!s.a.isValid() || !s.b.isValid() || s.effect < 0 || s.effect > 9 || s.speed < 1 || s.speed > 10 ||
        s.direction < 0 || s.direction > 3 || s.brightness < 0 || s.brightness > 100)
      return false;
    parsed[index++] = s;
  }
  result = parsed;
  return true;
}

QColor sample(const Style& s, int id, QPointF pos, double seconds) {
  constexpr double tau = 6.283185307179586;
  double t = seconds * s.speed / 12;
  if (!s.smooth) t = std::floor(t * 12) / 12;
  double x = pos.x(), y = pos.y();
  double u = s.direction < 2 ? x : y;
  if (s.direction % 2) u = 1 - u;
  double radius = std::hypot(x - .5, y - .5);
  double light = s.brightness / 100., mix = 0;
  auto rainbow = [](double h) { return QColor::fromHsvF(h - std::floor(h), .9, 1); };
  QColor c = s.a;
  switch (s.effect) {
    case 1:
      light *= .5 + .5 * std::sin(t * tau);
      break;
    case 2: {
      double p = u * (s.direction < 2 ? 735 : 280);
      mix = .5 + .25 * std::sin((t + p / 500) * tau) + .15 * std::sin((t + p / 800) * tau);
      mix = mix < .5 ? 2 * mix * mix : 1 - 2 * (1 - mix) * (1 - mix);
      break;
    }
    case 3:
      c = rainbow(t);
      break;
    case 4:
      light *= std::exp(-8 * std::fmod(t + 1 - u, 1.));
      break;
    case 5:
      mix = .5 + .5 * std::cos((radius * 3 - t) * tau);
      break;
    case 6:
      light *= std::pow(std::max(0., std::sin(t * (3 + id % 11) + id * 37)), 8);
      break;
    case 7:
      mix = u;
      break;
    case 8:
      c = rainbow(u - t);
      break;
    case 9:
      c = rainbow(radius + std::atan2(y - .5, x - .5) / tau - t);
      break;
  }
  auto channel = [&](int a, int b) { return qRound((a + (b - a) * mix) * light); };
  return QColor(channel(c.red(), s.b.red()), channel(c.green(), s.b.green()), channel(c.blue(), s.b.blue()));
}

class Board : public QWidget {
 public:
  Scene scene;
  int group = 0;
  Selection selected;
  std::array<QPointF, 311> positions;
  QElapsedTimer clock;
  std::function<void()> changed;
  Board() {
    setMinimumHeight(260);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    for (auto k : keys) positions[k.id] = {(k.x + .5 * k.w) / 735, (k.y + .5 * k.h) / 280};
    for (int i = 101; i < 311; ++i) positions[i] = {(i - 101) / 209., .5};
    for (int i = 0; i < 311; ++i) scene[i].a = QColor::fromHsv(int(positions[i].x() * 245), 245, 216);
    clock.start();
  }
  void select(bool all) {
    selected.reset();
    if (all)
      for (int i = ranges[group]; i < ranges[group + 1]; ++i) selected.set(i);
    changed();
  }
  template <class F>
  void boxes(F draw) {
    double scale = std::min(width() / 735., height() / 280.);
    auto box = [&](int i, double x, double y, double w, double h, QString name) {
      draw(i,
           QRectF((width() - 735 * scale) / 2 + x * scale, (height() - 280 * scale) / 2 + y * scale, w * scale,
                  h * scale),
           name);
    };
    if (!group) {
      for (auto k : keys) box(k.id, k.x, k.y, k.w, k.h, k.name);
    } else {
      for (int i = ranges[group]; i < ranges[group + 1]; ++i) {
        int n = i - ranges[group];
        box(i, n % 18 * 41, n / 18 * 35, 38, 32, QString::number(i));
      }
    }
  }
  void paintEvent(QPaintEvent*) override {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    double t = clock.elapsed() / 1000.;
    boxes([&](int i, QRectF r, QString name) {
      auto color = sample(scene[i], i, positions[i], t);
      p.setPen(QPen(selected[i] ? palette().color(QPalette::Text) : color, selected[i] ? 2 : 1));
      p.setBrush(color);
      p.drawRoundedRect(r.adjusted(1, 1, -1, -1), 4, 4);
      auto font = p.font();
      font.setPixelSize(
          qBound(8, int(std::min(r.height() * .52, r.width() / std::max(1, int(name.size())) * 1.35)), 13));
      p.setFont(font);
      p.setPen(qGray(color.rgb()) > 155 ? Qt::black : Qt::white);
      if (i >= 16 && i <= 19) {
        // Draw transport controls even when the desktop has no media glyphs.
        p.save();
        p.translate(r.center());
        auto scale = std::min(r.width() / 20, r.height() / 16);
        p.scale(i == 18 ? -scale : scale, scale);
        p.setBrush(p.pen().color());
        p.setPen(Qt::NoPen);
        if (i == 17)
          p.drawRect(QRectF(-4, -4, 8, 8));
        else {
          p.drawPolygon(QPolygonF{{-6, -4}, {0, 0}, {-6, 4}});
          if (i == 16)
            p.drawRect(QRectF(1, -4, 1.6, 8));
          else
            p.drawPolygon(QPolygonF{{0, -4}, {5, 0}, {0, 4}});
          p.drawRect(QRectF(4.5, -4, 1.6, 8));
        }
        p.restore();
      } else
        p.drawText(r, Qt::AlignCenter, name);
    });
  }
  QPointF start;
  Selection before;
  void mousePressEvent(QMouseEvent* e) override {
    if (e->button() != Qt::LeftButton) return;
    start = e->position();
    before = e->modifiers().testFlag(Qt::ControlModifier) ? selected : Selection{};
    selected = before;
    boxes([&](int i, QRectF r, QString) {
      if (r.contains(start)) selected.flip(i);
    });
    changed();
  }
  void mouseMoveEvent(QMouseEvent* e) override {
    if (!(e->buttons() & Qt::LeftButton)) return;
    auto area = QRectF(start, e->position()).normalized().adjusted(-.5, -.5, .5, .5);
    selected = before;
    boxes([&](int i, QRectF r, QString) {
      if (area.intersects(r)) selected.flip(i);
    });
    changed();
  }
};

class Editor : public QWidget {
  Board* board = new Board;
  QFutureWatcher<QString> worker;
  std::shared_ptr<lighting::Device> device = std::make_shared<lighting::Device>();
  Scene applied;
  bool active = false, busy = false, stopping = false, animated = false, pending = false;
  QLabel* status = ui::label("仅预览", "sub");
  QPushButton* apply = new QPushButton("应用");
  QPushButton* stop = new QPushButton("停止");
  QTimer timer;
  void send() {
    if (busy) {
      pending = true;
      return;
    }
    pending = false;
    busy = true;
    auto d = device;
    std::vector<lighting::Color> frame;
    double t = board->clock.elapsed() / 1000.;
    for (int i = 0; i < 311; ++i) {
      auto c = sample(applied[i], i, board->positions[i], t);
      frame.push_back({uint8_t(c.red()), uint8_t(c.green()), uint8_t(c.blue())});
    }
    worker.setFuture(QtConcurrent::run([d, frame = std::move(frame)] {
      if (d->open() && d->send(frame)) return QString{};
      return ui::str(d->error);
    }));
  }
  void releaseDevice() {
    active = false;
    stopping = true;
    stop->setEnabled(false);
    apply->setEnabled(false);
    if (busy) return;
    busy = true;
    worker.setFuture(QtConcurrent::run([d = device] {
      d->close();
      return ui::str(d->error);
    }));
  }

 public:
  explicit Editor(bool test) {
    using namespace ui;
    auto* layout = column(this, 8);
    Card params(layout, "设置");
    params.icon(7);
    auto* sliders = new QGridLayout;
    params.row->addLayout(sliders);
    auto* brightness = new QSlider(Qt::Horizontal);
    auto* speed = new QSlider(Qt::Horizontal);
    auto* smooth = new QCheckBox;
    auto* percent = label("");
    auto* rate = label("");
    brightness->setRange(0, 100);
    speed->setRange(1, 10);
    brightness->setMinimumWidth(170);
    sliders->addWidget(label("亮度"), 0, 0);
    sliders->addWidget(brightness, 0, 1);
    sliders->addWidget(percent, 0, 2);
    sliders->addWidget(label("速度"), 1, 0);
    sliders->addWidget(speed, 1, 1);
    sliders->addWidget(rate, 1, 2);
    sliders->addWidget(label("平滑过渡"), 2, 0);
    sliders->addWidget(smooth, 2, 2);
    auto* panel = new QFrame;
    panel->setObjectName("card");
    layout->addWidget(panel);
    auto* row = new QHBoxLayout(panel);
    row->setContentsMargins(24, 18, 24, 18);
    row->setSpacing(22);
    row->addWidget(board, 1);
    board->setToolTip("拖动框选，按 Ctrl 点击可增减选区。");
    auto* side = column(nullptr, 10);
    row->addLayout(side);
    side->addStretch();
    side->addWidget(label("目标区域", "sub"));
    auto* group = new QComboBox;
    side->addWidget(group);
    group->addItems({"键盘", "灯带 101–242", "后部 243–298", "其他 299–310"});
    side->addSpacing(10);
    side->addWidget(label("选择", "sub"));
    auto* buttons = new QHBoxLayout;
    side->addLayout(buttons);
    auto* all = new QPushButton("全选");
    auto* none = new QPushButton("取消");
    buttons->addWidget(all);
    buttons->addWidget(none);
    side->addStretch();
    Card style(layout, "灯光效果");
    auto* effect = style.add(new QComboBox);
    effect->addItems({"静态", "呼吸", "波浪", "彩虹", "流星", "涟漪", "闪烁", "渐变", "彩虹波浪", "螺旋彩虹"});
    auto* direction = style.add(new QComboBox);
    direction->addItems({"向右", "向左", "向下", "向上"});
    auto* a = style.add(new QPushButton);
    auto* b = style.add(new QPushButton);
    auto* actions = new QHBoxLayout;
    layout->addLayout(actions);
    actions->addWidget(status, 1);
    status->setWordWrap(true);
    auto* save = new QPushButton("保存");
    auto* load = new QPushButton("导入");
    auto* exportFile = new QPushButton("导出");
    for (auto button : {save, load, exportFile, apply, stop}) actions->addWidget(button);
    decode(QSettings().value("lighting/lampArray").toByteArray(), board->scene);
    board->changed = [=, this] {
      board->update();
      auto count = board->selected.count();
      style.box->setEnabled(count);
      params.box->setEnabled(count);
      style.hint(QString("已选 %1 个灯位").arg(count));
      if (!count) return;
      int i = 0;
      while (!board->selected[i]) ++i;
      const auto& s = board->scene[i];
      QSignalBlocker e(effect), d(direction), l(brightness), v(speed), h(smooth);
      effect->setCurrentIndex(s.effect);
      direction->setCurrentIndex(s.direction);
      brightness->setValue(s.brightness);
      speed->setValue(s.speed);
      percent->setText(QString("%1%").arg(s.brightness));
      smooth->setChecked(s.smooth);
      rate->setText(QString("%1%").arg(s.speed * 10));
      auto swatch = [](QPushButton* button, QColor c) {
        button->setText(c.name().toUpper());
        button->setStyleSheet(
            QString("background:%1;color:%2").arg(c.name(), qGray(c.rgb()) > 140 ? "black" : "white"));
      };
      swatch(a, s.a);
      swatch(b, s.b);
      b->setVisible(s.effect == 2 || s.effect == 5 || s.effect == 7);
      a->setVisible(s.effect != 3 && s.effect < 8);
      direction->setVisible(s.effect == 2 || s.effect == 4 || s.effect == 7 || s.effect == 8);
      speed->setEnabled(s.effect != 0 && s.effect != 7);
    };
    board->select(true);
    connect(group, &QComboBox::currentIndexChanged, this, [this](int i) {
      board->group = i;
      board->select(true);
    });
    connect(all, &QPushButton::clicked, this, [this] { board->select(true); });
    connect(none, &QPushButton::clicked, this, [this] { board->select(false); });
    auto edit = [this](auto field, auto value) {
      for (int i = 0; i < 311; ++i)
        if (board->selected[i]) board->scene[i].*field = value;
      board->changed();
      status->setText(active ? "预览已修改，设备仍使用上次应用的配置" : "仅预览");
    };
    connect(effect, &QComboBox::currentIndexChanged, this, [edit](int i) { edit(&Style::effect, i); });
    connect(direction, &QComboBox::currentIndexChanged, this, [edit](int i) { edit(&Style::direction, i); });
    connect(smooth, &QCheckBox::toggled, this, [edit](bool on) { edit(&Style::smooth, on); });
    connect(speed, &QSlider::valueChanged, this, [edit](int i) { edit(&Style::speed, i); });
    connect(brightness, &QSlider::valueChanged, this, [edit](int i) { edit(&Style::brightness, i); });
    for (auto button : {a, b})
      connect(button, &QPushButton::clicked, this, [=, this] {
        auto color = QColorDialog::getColor(QColor(button->text()), this);
        if (color.isValid()) edit(button == a ? &Style::a : &Style::b, color);
      });
    connect(save, &QPushButton::clicked, this, [this] {
      QSettings settings;
      settings.setValue("lighting/lampArray", encode(board->scene));
      settings.sync();
      status->setText(settings.status() == QSettings::NoError ? "已保存至本机" : "保存失败");
    });
    connect(load, &QPushButton::clicked, this, [this] {
      QFile f(QFileDialog::getOpenFileName(this, "导入灯光配置", {}, "JSON (*.json)"));
      if (f.fileName().isEmpty()) return;
      if (f.open(QIODevice::ReadOnly) && f.size() < 131072 && decode(f.readAll(), board->scene)) {
        board->changed();
        status->setText("已导入预览");
      } else
        status->setText("无法读取或配置无效");
    });
    connect(exportFile, &QPushButton::clicked, this, [this] {
      QSaveFile f(QFileDialog::getSaveFileName(this, "导出灯光配置", "LampArray.json", "JSON (*.json)"));
      if (f.fileName().isEmpty()) return;
      auto data = encode(board->scene);
      status->setText(f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit() ? "已导出"
                                                                                                 : "导出失败");
    });
    stop->setEnabled(false);
    apply->setEnabled(!test && !qEnvironmentVariableIsSet("LLT_SYSFS_ROOT"));
    connect(apply, &QPushButton::clicked, this, [this] {
      applied = board->scene;
      animated =
          std::any_of(applied.begin(), applied.end(), [](const Style& s) { return s.effect && s.effect != 7; });
      active = true;
      apply->setEnabled(false);
      stop->setEnabled(true);
      status->setText("正在应用…");
      send();
    });
    connect(stop, &QPushButton::clicked, this, [this] { releaseDevice(); });
    connect(&worker, &QFutureWatcher<QString>::finished, this, [this] {
      busy = false;
      QString error = worker.result();
      if (stopping && !device->lamps.empty()) {
        releaseDevice();
        return;
      }
      if (stopping || !error.isEmpty()) {
        active = stopping = false;
        stop->setEnabled(false);
        apply->setEnabled(true);
        status->setText(error.isEmpty() ? "已停止" : error);
      } else if (pending) {
        send();
      } else if (!apply->isEnabled()) {
        apply->setEnabled(true);
        status->setText("已应用");
      }
    });
    connect(&timer, &QTimer::timeout, this, [this] {
      if (board->isVisible() && std::any_of(board->scene.begin(), board->scene.end(),
                                            [](const Style& s) { return s.effect && s.effect != 7; }))
        board->update();
      if (active && animated && !busy) send();
    });
    timer.start(40);
  }
};
}  // namespace

QVBoxLayout* addLampEditor(QVBoxLayout* v, bool test) {
  auto* selector = new QComboBox;
  selector->addItems({"四区背光", "LampArray 逐键灯光"});
  v->addWidget(selector);
  auto* zones = new QWidget;
  auto* editor = new Editor(test);
  v->addWidget(zones);
  v->addWidget(editor);
  editor->hide();
  QObject::connect(selector, &QComboBox::currentIndexChanged, editor, [zones, editor](int i) {
    zones->setVisible(i == 0);
    editor->setVisible(i == 1);
  });
  return ui::column(zones, 8);
}

bool lampEditorSelfTest() {
  Selection seen;
  for (auto k : keys) {
    if (k.id < 0 || k.id > 100 || seen[k.id]) return false;
    seen.set(k.id);
  }
  Scene a, b;
  a[310].effect = 9;
  a[255].brightness = 0;
  if (seen.count() != 101 || !decode(encode(a), b) || encode(a) != encode(b) || decode("[]", b) ||
      sample(b[255], 255, {}, 1) != Qt::black)
    return false;
  return sample(b[310], 310, {}, 0) != sample(b[310], 310, {}, 1);
}
