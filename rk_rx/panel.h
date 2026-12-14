// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "engine.h"
#include <QtWidgets/QApplication>
#include <QtWidgets/QPushButton>
#include <QtWidgets/QShortcut>
#include <QtWidgets/QWidget>
#include <QtGui/QPainter>
#include <QtGui/QPainterPath>
#include <QtGui/QKeyEvent>
#include <QtGui/QCloseEvent>
#include <QtGui/QMouseEvent>
#include <QtCore/QTimer>
#include <QtCore/QDir>
#include <QtCore/QTemporaryDir>
#include <QtCore/QProcess>
#include <QtCore/QFile>
#include <QtCore/QLockFile>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonArray>
#include <QtCore/QSaveFile>
#include <QtCore/QStandardPaths>
#include <QtCore/QDateTime>
#include <QtCore/QTextStream>
#include <QtCore/QSocketNotifier>
#include <QtWidgets/QMessageBox>

enum class Mode { Idle, Auth, Opening, Search, Live, Ending, Ready, Error };
namespace theme
{
const QColor bg("#101418"), pane("#192027"), view("#090e12"), border("#28333b");
const QColor fg("#f0f4f6"), hint("#9aaab6"), accent("#55e2bd"), wait("#f5c468"), error("#ff917d");
static QFont font(int size, int weight = QFont::Normal, bool numeric = false)
{
    QFont f(numeric ? "DejaVu Sans Mono" : "Noto Sans CJK SC");
    f.setPixelSize(size);
    f.setWeight(weight);
    return f;
}
static void rect(QPainter &p, QRectF r, int radius, QColor colour)
{
    p.setPen(Qt::NoPen);
    p.setBrush(colour);
    p.drawRoundedRect(r, radius, radius);
}
static void text(QPainter &p, QRect r, const QString &s, int size, QColor c,
                 int weight = QFont::Normal, int flags = Qt::AlignLeft | Qt::AlignVCenter,
                 bool num = false)
{
    p.setFont(font(size, weight, num));
    p.setPen(c);
    p.drawText(r, flags, s);
}
static void logo(QPainter &p, QRectF r, QColor c)
{
    p.save();
    p.translate(r.center());
    p.scale(r.width() / 32., r.height() / 32.);
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(c, 3.2, Qt::SolidLine, Qt::RoundCap));
    const int h[] = {3, 8, 4, 12, 6, 2};
    for (int j = 0; j < 6; ++j)
        p.drawLine(QPointF(-12.5 + j * 5, -h[j]), QPointF(-12.5 + j * 5, h[j]));
    p.restore();
}
static QIcon icon(int size = 128)
{
    QPixmap a(size, size);
    a.fill(Qt::transparent);
    QPainter p(&a);
    p.setRenderHint(QPainter::Antialiasing);
    rect(p, a.rect(), size / 4, accent);
    logo(p, QRectF(size * .16, size * .16, size * .68, size * .68), bg);
    p.end();
    return QIcon(a);
}
static QIcon play(bool stop, QColor c)
{
    QPixmap a(24, 24);
    a.fill(Qt::transparent);
    QPainter p(&a);
    p.setRenderHint(QPainter::Antialiasing);
    if (stop)
        rect(p, {5, 5, 14, 14}, 3, c);
    else {
        QPainterPath b;
        b.moveTo(6, 4);
        b.lineTo(20, 12);
        b.lineTo(6, 20);
        b.closeSubpath();
        p.fillPath(b, c);
    }
    p.end();
    return QIcon(a);
}
static QIcon expand(bool full)
{
    QPixmap a(22, 22);
    a.fill(Qt::transparent);
    QPainter p(&a);
    p.setRenderHint(QPainter::Antialiasing);
    p.translate(11, 11);
    p.setPen(QPen(fg, 1.7, Qt::SolidLine, Qt::RoundCap));
    for (int j = 0; j < 4; j++) {
        int k = full ? 3 : 8, b = full ? 8 : 3;
        p.drawLine(k, k, k, b);
        p.drawLine(k, k, b, k);
        p.rotate(90);
    }
    p.end();
    return QIcon(a);
}
} // namespace theme
struct Panel : QWidget {
    Mode mode = Mode::Idle;
    Picture picture;
    bool visibleFrame = false, replay = false;
    QString hintText = QStringLiteral("请断开板载 Wi-Fi 连接，保持有线网络和 HDMI 连接。");
    double rate = 0, fps = 0;
    uint64_t seconds = 0;
    QPushButton action{this}, expand{this};
    QRect viewArea, side;
    explicit Panel()
    {
        setWindowTitle("SkyTune RK  ·  模拟图传接收");
        setWindowIcon(theme::icon());
        setAttribute(Qt::WA_OpaquePaintEvent);
        resize(1160, 754);
        setMinimumSize(908, 610);
        action.setFocusPolicy(Qt::NoFocus);
        action.setFont(theme::font(17, QFont::DemiBold));
        action.setIconSize({22, 22});
        action.setCursor(Qt::PointingHandCursor);
        action.setToolTip("空格键可开始或停止接收");
        expand.setFocusPolicy(Qt::NoFocus);
        expand.setAccessibleName("全屏预览");
        expand.setCursor(Qt::PointingHandCursor);
        expand.setIcon(theme::expand(false));
        expand.setIconSize({20, 20});
        expand.setStyleSheet("QPushButton{background:#202931;border:1px solid "
                             "#303d47;border-radius:8px;}QPushButton:hover{background:#34424c;}");
        expand.setToolTip("双击画面或按 F11 切换全屏");
        connect(&expand, &QPushButton::clicked, this, [this] { toggleFull(); });
        setMode(Mode::Idle);
    }
    bool active() const
    {
        return mode == Mode::Live || mode == Mode::Search || mode == Mode::Opening ||
               mode == Mode::Auth;
    }
    QColor stateColor() const
    {
        using namespace theme;
        if (mode == Mode::Live || mode == Mode::Ready)
            return accent;
        if (mode == Mode::Error)
            return error;
        if (active() || mode == Mode::Ending)
            return wait;
        return hint;
    }
    QString state() const
    {
        switch (mode) {
        case Mode::Auth:
            return "等待授权";
        case Mode::Opening:
            return "正在启动";
        case Mode::Live:
            return replay ? "离线回放" : "正在接收";
        case Mode::Search:
            return "等待同步";
        case Mode::Ending:
            return replay ? "结束回放" : "正在恢复";
        case Mode::Ready:
            return replay ? "回放结束" : "已停止";
        case Mode::Error:
            return "需要检查";
        default:
            return "待机";
        }
    }
    void setMode(Mode next, const QString &message = {})
    {
        mode = next;
        if (!message.isEmpty())
            hintText = message;
        bool stop = active();
        action.setEnabled(mode != Mode::Ending);
        action.setText(mode == Mode::Ending ? " 正在停止"
                       : stop               ? (mode == Mode::Auth ? " 取消启动" : " 停止接收")
                                            : " 开始接收");
        action.setIcon(theme::play(stop, stop ? theme::error : theme::bg));
        QString style = "QPushButton{border:0;border-radius:10px;color:%1;background:%2;}"
                        "QPushButton:hover{background:%3;}QPushButton:pressed{padding-top:2px;}"
                        "QPushButton:disabled{background:#34404b;color:#b5bfc7;}";
        action.setStyleSheet(stop ? style.arg("#ff9c8b", "#422e2e", "#5a3835")
                                  : style.arg("#06271f", "#55e2bd", "#79efd1"));
        update();
    }
    void toggleFull()
    {
        if (isFullScreen())
            showNormal();
        else
            showFullScreen();
        arrange();
    }
    void arrange()
    {
        int w = width(), h = height();
        int pw = w >= 1130 ? 286 : (w >= 1000 ? 258 : 240);
        expand.setIcon(theme::expand(isFullScreen()));
        if (isFullScreen()) {
            viewArea = rect();
            action.hide();
            expand.setGeometry(w - 50, 14, 36, 36);
            expand.setVisible(w > h * 4 / 3 + 110);
        } else {
            side = QRect(w - 22 - pw, 76, pw, h - 128);
            viewArea = QRect(22, 76, side.x() - 38, h - 128);
            action.setGeometry(side.x() + 20, side.bottom() - 70, pw - 40, 50);
            action.show();
            expand.setGeometry(w - 58, 20, 36, 36);
            expand.show();
        }
        update();
    }
    void resizeEvent(QResizeEvent *) override
    {
        arrange();
    }
    void mouseDoubleClickEvent(QMouseEvent *e) override
    {
        if (e->button() == Qt::LeftButton && viewArea.contains(e->pos()))
            toggleFull();
    }
    void drawVideo(QPainter &p)
    {
        using namespace theme;
        const auto v = viewArea;
        p.save();
        if (isFullScreen())
            p.fillRect(v, Qt::black);
        else {
            QPainterPath mask;
            mask.addRoundedRect(v, 13, 13);
            p.setClipPath(mask);
            p.fillRect(v, view);
        }
        int x = v.center().x(), y = v.center().y();
        if (visibleFrame && picture.h) {
            int unit = std::min(v.width() / 4, v.height() / 3);
            auto dst = QRect(0, 0, 4 * unit, 3 * unit);
            dst.moveCenter(v.center());
            QImage image(picture.px.data(), 720, picture.h, 720 * 4, QImage::Format_RGBA8888);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            p.drawImage(dst, image);
        } else {
            const int d = std::max(32, v.height() / 12);
            p.setPen(QPen(QColor("#162028")));
            for (int i = x % d; i < v.right(); i += d)
                p.drawLine(i, v.top(), i, v.bottom());
            for (int j = y % d; j < v.bottom(); j += d)
                p.drawLine(v.left(), j, v.right(), j);
            QRadialGradient fade(x, y, std::max(v.height(), v.width()) * .6);
            fade.setColorAt(0, QColor(9, 14, 18, 242));
            fade.setColorAt(1, QColor(9, 14, 18, 64));
            p.fillRect(v, fade);
            for (int i : {-1, 1})
                for (int j : {-1, 1}) {
                    int a = x + i * (v.width() / 2 - 26), b = y + j * (v.height() / 2 - 26);
                    p.setPen(QPen(QColor("#344852"), 2));
                    p.drawLine(a, b, a - i * 17, b);
                    p.drawLine(a, b, a, b - j * 17);
                }
            const QColor cc = mode == Mode::Error ? error : accent;
            p.setPen(QPen(QColor("#22323a"), 1));
            p.setBrush(QColor("#111d22"));
            p.drawEllipse(QPointF(x, y - 49), 39, 39);
            logo(p, QRectF(x - 20, y - 69, 40, 40), cc);
            const QString title = mode == Mode::Idle      ? "等待接收"
                                  : mode == Mode::Ready   ? "接收已停止"
                                  : mode == Mode::Error   ? "未能完成接收"
                                  : mode == Mode::Auth    ? "请在系统窗口中授权"
                                  : mode == Mode::Opening ? "正在连接 MT7921E"
                                  : mode == Mode::Ending  ? "正在结束接收"
                                                          : "等待视频同步";
            QString detail = mode == Mode::Error     ? "请查看下方状态信息"
                             : mode == Mode::Auth    ? "系统授权后开始采样"
                             : mode == Mode::Search  ? "请检查 5865 MHz 图传和摄像头信号"
                             : mode == Mode::Ending  ? "完成校验后可再次接收"
                             : mode == Mode::Opening ? "接收器初始化中"
                                                     : "点击「开始接收」或按空格键";
            text(p, {x - 240, y + 4, 480, 36}, title, 22, fg, QFont::DemiBold, Qt::AlignCenter);
            text(p, {x - 245, y + 44, 490, 29}, detail, 15, hint, QFont::Normal, Qt::AlignCenter);
        }
        p.restore();
    }
    void paintEvent(QPaintEvent *ev) override
    {
        using namespace theme;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.fillRect(rect(), bg);
        if (ev->rect().intersects(viewArea))
            drawVideo(p);
        if (isFullScreen() || viewArea.contains(ev->rect()))
            return;
        const int w = width(), h = height();
        theme::rect(p, {22, 20, 36, 36}, 10, accent);
        logo(p, {28, 26, 24, 24}, bg);
        text(p, {70, 16, 135, 41}, "SkyTune", 23, fg, QFont::Bold);
        text(p, {176, 18, 52, 40}, "RK", 19, accent, QFont::Bold);
        p.setPen(border);
        p.drawLine(221, 26, 221, 49);
        text(p, {238, 18, 320, 40}, "模拟图传接收", 16, hint, QFont::Medium);
        QColor col = stateColor(), light = col;
        light.setAlpha(22);
        auto badge = QRect(w - 220, 21, 144, 34);
        theme::rect(p, badge, 17, light);
        p.setBrush(col);
        p.setPen(Qt::NoPen);
        p.drawEllipse(QPoint(w - 200, 38), 4, 4);
        text(p, {w - 190, 20, 105, 36}, mode == Mode::Live && !replay ? "LIVE   接收中" : state(),
             15, col, QFont::DemiBold, Qt::AlignCenter);
        theme::rect(p, side, 13, pane);
        int x = side.x() + 21, r = side.right() - 21, y = side.y(), sw = r - x;
        auto rule = [&](int yy) {
            p.setPen(QPen(border));
            p.drawLine(x, yy, r, yy);
        };
        auto row = [&](int pos, const QString &title, const QString &value, QColor c,
                       bool num = false) {
            text(p, {x, pos, 90, 28}, title, 14, hint);
            text(p, {x + 52, pos, sw - 52, 28}, value, 15, c, QFont::DemiBold,
                 Qt::AlignRight | Qt::AlignVCenter, num);
        };
        int gap = (side.height() - 249) / 7;
        text(p, {x, y + 18, sw, 25}, "图传频率", 14, hint);
        text(p, {x - 1, y + 39, 134, 57}, "5865", 43, fg, QFont::DemiBold,
             Qt::AlignLeft | Qt::AlignVCenter, true);
        text(p, {x + 121, y + 57, 80, 32}, "MHz", 18, accent, QFont::Medium);
        row(y + 103, "网卡", "MT7921E  ·  PCIe", fg);
        row(y + 103 + gap, "采样率", "40 MS/s", fg);
        int sep = y + 111 + gap * 2;
        rule(sep);
        int ay = sep + 11;
        row(ay, "视频",
            visibleFrame ? QString(picture.h == 576 ? "PAL" : "NTSC") +
                               (picture.colour ? "  彩色" : "  灰度")
                         : "—",
            fg);
        row(ay + gap, "场率", visibleFrame ? QString::number(fps, 'f', 1) + " Hz" : "—", fg, true);
        row(ay + 2 * gap, "吞吐量", rate > 0 ? QString::number(rate, 'f', 1) + " MB/s" : "—", fg,
            true);
        row(ay + 3 * gap, "行同步",
            visibleFrame ? QString::number(picture.lock * 100, 'f', 1) + " %" : "—",
            visibleFrame ? accent : fg, true);
        int sy = ay + 3 * gap + 32;
        theme::rect(p, QRect(x, sy, sw, 5), 2, border);
        if (visibleFrame)
            theme::rect(p, QRect(x, sy, int(sw * std::clamp(picture.lock, 0.f, 1.f)), 5), 2,
                        accent);
        QString time = QString("%1:%2:%3")
                           .arg(qulonglong(seconds / 3600), 2, 10, QChar('0'))
                           .arg(qulonglong(seconds / 60 % 60), 2, 10, QChar('0'))
                           .arg(qulonglong(seconds % 60), 2, 10, QChar('0'));
        row(side.bottom() - 113, "采集时间", time, fg, true);
        const auto foot = theme::font(13);
        QString desc = QFontMetrics(foot).elidedText(hintText, Qt::ElideRight, w - 323);
        text(p, {23, h - 46, w - 314, 37}, desc, 13, mode == Mode::Error ? error : hint);
        text(p, {w - 285, h - 46, 260, 37}, "仅接收   ·   不录制    |    F11 全屏", 13, hint,
             QFont::Medium, Qt::AlignRight | Qt::AlignVCenter);
    }
};
