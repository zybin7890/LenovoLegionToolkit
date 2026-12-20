#include "widgets.hpp"
#include <QBuffer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QDialog>
#include <QImageReader>
#include <QMessageBox>
#include <QProcess>
#include <QtEndian>

void addLogoEditor(ui::Card boot, bool isolated) {
  auto* edit = boot.add(new QPushButton("自定义"));
  QObject::connect(edit, &QPushButton::clicked, edit, [=] {
    QFile info("/sys/firmware/efi/efivars/LBLDESP-871455d0-5576-4fb8-9865-af0824463b9e");
    QByteArray raw;
    if (!isolated && info.open(QIODevice::ReadOnly)) raw = info.readAll();
    int w = 0, h = 0;
    if (raw.size() == 14 && (raw[13] & 16)) {
      w = qFromLittleEndian<qint32>(raw.constData() + 5);
      h = qFromLittleEndian<qint32>(raw.constData() + 9);
    }
    bool supported = w > 0 && h > 0 && w <= 8192 && h <= 8192 && qint64(w) * h < 5500000 &&
                     QFileInfo("/usr/bin/pkexec").isExecutable() &&
                     QFileInfo("/sys/firmware/efi/efivars/LBLDVC-871455d1-5576-4fb8-9865-af0824463c9f").exists();
    QDialog dlg(boot.box);
    dlg.setWindowTitle("启动徽标");
    dlg.setMinimumWidth(580);
    auto* v = new QVBoxLayout(&dlg);
    auto* preview = ui::label("选择图像");
    preview->setAlignment(Qt::AlignCenter);
    preview->setFixedSize(560, 315);
    preview->setStyleSheet("background:black;color:#ddd");
    v->addWidget(preview);
    auto* hint = ui::label(supported ? QString("固件上限 %1 × %2，等比缩放并居中。").arg(w).arg(h)
                                     : "当前设备未提供可用的 Lenovo BMP 徽标接口或缺少授权工具，仅可预览。");
    hint->setWordWrap(true);
    v->addWidget(hint);
    auto* row = new QHBoxLayout;
    v->addLayout(row);
    auto* choose = new QPushButton("选择图像");
    auto* apply = new QPushButton("应用");
    auto* reset = new QPushButton("恢复默认");
    row->addWidget(choose);
    row->addStretch();
    row->addWidget(reset);
    row->addWidget(apply);
    reset->setEnabled(supported && raw[4] == 1);
    apply->setEnabled(false);
    QByteArray bytes;
    QObject::connect(choose, &QPushButton::clicked, &dlg, [&] {
      auto name = QFileDialog::getOpenFileName(&dlg, "选择启动徽标", {}, "图像 (*.bmp *.jpg *.jpeg *.png)");
      if (name.isEmpty()) return;
      QImageReader reader(name);
      reader.setAutoTransform(true);
      auto img = reader.read();
      if (img.isNull()) {
        hint->setText(reader.errorString());
        return;
      }
      QImage canvas(supported ? QSize(w, h) : QSize(1280, 720), QImage::Format_RGB888);
      canvas.fill(Qt::black);
      auto fitted = img.scaled(canvas.size(), Qt::KeepAspectRatio, Qt::SmoothTransformation);
      QPainter painter(&canvas);
      painter.drawImage((canvas.width() - fitted.width()) / 2, (canvas.height() - fitted.height()) / 2, fitted);
      painter.end();
      preview->setPixmap(
          QPixmap::fromImage(canvas.scaled(preview->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation)));
      bytes.clear();
      QBuffer buffer(&bytes);
      buffer.open(QIODevice::WriteOnly);
      apply->setEnabled(canvas.save(&buffer, "BMP") && supported && bytes.size() <= 16 * 1024 * 1024);
    });
    auto write = [&](bool clear) {
      if (!supported || (!clear && bytes.isEmpty())) return;
      if (QMessageBox::warning(&dlg, "确认修改启动徽标",
                               "此操作会修改 EFI 分区和固件变量，重启后生效。操作时请勿关机。继续吗？",
                               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      auto* proc = new QProcess(boot.box);
      edit->setEnabled(false);
      boot.hint("正在等待系统授权，请勿关闭程序。");
      QObject::connect(proc, &QProcess::errorOccurred, proc, [boot, edit, proc](auto e) {
        if (e == QProcess::FailedToStart) {
          boot.hint(proc->errorString());
          edit->setEnabled(true);
          proc->deleteLater();
        }
      });
      QObject::connect(proc, &QProcess::finished, proc, [boot, edit, proc](int rc, QProcess::ExitStatus exit) {
        QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        boot.hint(rc == 0 && exit == QProcess::NormalExit ? "写入和回读已完成，重启后检查。"
                  : err.isEmpty()                         ? "未获授权或写入中断，请检查设置。"
                                                          : err.left(280));
        edit->setEnabled(true);
        proc->deleteLater();
      });
      proc->start("/usr/bin/pkexec", {"/usr/lib/lenovo-legion-toolkit/boot-logo", clear ? "reset" : "set"});
      if (!clear) proc->write(bytes);
      proc->closeWriteChannel();
      dlg.accept();
    };
    QObject::connect(apply, &QPushButton::clicked, &dlg, [&] { write(false); });
    QObject::connect(reset, &QPushButton::clicked, &dlg, [&] { write(true); });
    dlg.exec();
  });
}
