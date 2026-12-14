// SPDX-License-Identifier: GPL-2.0-only
#include "panel.h"
#include "offline.h"
#include <QtCore/QRegularExpression>
#include <QtCore/QFileInfo>
#include <QtCore/QTimer>
#include <QtGui/QScreen>

// The privileged service is paired and installed independently of the GUI.
static const QString helper = QStringLiteral("/usr/local/libexec/mt7921e-sdr/session.py");
static QString runtime()
{
    return QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
}
static QString stamp()
{
    return QDateTime::currentDateTime().toString(Qt::ISODate);
}

struct Station : Panel {
    std::unique_ptr<QTemporaryDir> session;
    std::unique_ptr<Replay> simulation;
    std::unique_ptr<Engine> engine;
    QProcess service;
    QTimer timer;
    QJsonObject result;
    QByteArray buffer;
    Clock::time_point opened{}, started{}, lastPic{}, lastStats{}, lastHDMI{}, stopAt{},
        firstShown{};
    uint64_t samples0 = 0, shown = 0, shown0 = 0, colour = 0;
    bool closing = false, userStop = false, restored = false, switched = false, complete = false;
    bool abortIssued = false;
    int benchSec = 0, rounds = 0, pilotSeconds = 0;
    QString input, path, reason;
    double maxGap = 0;
    Station()
    {
        connect(&action, &QPushButton::clicked, this, [this] { toggle(); });
        auto key = [this](int k, auto cb) {
            auto *s = new QShortcut(QKeySequence(k), this);
            s->setAutoRepeat(false);
            connect(s, &QShortcut::activated, this, cb);
        };
        key(Qt::Key_Space, [this] { toggle(); });
        key(Qt::Key_F11, [this] { toggleFull(); });
        key(Qt::Key_Escape, [this] {
            if (isFullScreen())
                toggleFull();
            else if (active())
                stop();
        });
        connect(&service, &QProcess::readyReadStandardOutput, this, [this] { logs(); });
        connect(&service, &QProcess::readyReadStandardError, this, [this] {
            auto e = service.readAllStandardError();
            if (e.size())
                std::fprintf(stderr, "AUTH %s\n", e.left(220).constData());
        });
        connect(&timer, &QTimer::timeout, this, [this] { tick(); });
        timer.setTimerType(Qt::PreciseTimer);
        service.setProgram("/usr/bin/pkexec");
        path = runtime() + "/skytune-rk-last.json";
    }
    void toggle()
    {
        if (mode == Mode::Ending)
            return;
        if (engine)
            stop();
        else
            start();
    }
    void closeEvent(QCloseEvent *e) override
    {
        if (!engine) {
            e->accept();
            return;
        }
        closing = true;
        e->ignore();
        if (isFullScreen())
            toggleFull();
        stop();
    }
    void prepare()
    {
        check(hdmi(), "HDMI");
        QFileInfo receiver(helper);
        check(receiver.isFile() && !receiver.isSymLink() && receiver.ownerId() == 0 &&
                  receiver.isExecutable() &&
                  !(receiver.permissions() & (QFile::WriteGroup | QFile::WriteOther)),
              "mt7921e-sdr");
        check(QFileInfo("/usr/bin/pkexec").isExecutable(), "authorization agent");
    }
    void start()
    {
        if (engine || service.state() != QProcess::NotRunning)
            return;
        reason.clear();
        buffer.clear();
        closing = userStop = restored = switched = complete = abortIssued = visibleFrame = false;
        samples0 = shown = shown0 = seconds = colour = 0;
        rate = fps = maxGap = 0;
        opened = lastStats = Clock::now();
        started = firstShown = lastPic = {};
        result = {{"start", stamp()}, {"mode", replay ? "offline" : "live"}, {"channel_mhz", 5865}};
        try {
            session = std::make_unique<QTemporaryDir>(runtime() + "/skytune-rk-XXXXXXXXXX");
            check(session->isValid(), "runtime directory");
            QString key = QFileInfo(session->path()).fileName();
            check(QRegularExpression("^skytune-rk-[a-zA-Z0-9]{10}$").match(key).hasMatch(),
                  "session format");
            if (!replay)
                prepare();
            engine = std::make_unique<Engine>();
            engine->start(session->path().toStdString(), replay);
            if (replay) {
                simulation = std::make_unique<Replay>();
                simulation->start(input.toStdString(), engine->src.name);
                setMode(Mode::Opening, "离线回放测试，未启用网卡。");
            } else {
                setMode(Mode::Auth, "请完成系统授权。接收期间 Wi-Fi 暂停，停止时将恢复原驱动。");
                service.setArguments({helper, "launch", key, QString::number(getpid())});
                service.start();
                service.closeWriteChannel();
            }
            timer.start(5);
        } catch (const std::exception &e) {
            if (engine)
                engine->abort();
            engine.reset();
            simulation.reset();
            session.reset();
            std::fprintf(stderr, "SETUP %s\n", e.what());
            setMode(Mode::Error,
                    QString("未启动。请确认 HDMI 已连接，mt7921e-sdr 已配对安装（%1）。")
                        .arg(e.what()));
            if (replay)
                QTimer::singleShot(20, [] { QCoreApplication::exit(2); });
        }
    }
    void stop()
    {
        if (!engine || userStop)
            return;
        bool auth = mode == Mode::Auth;
        userStop = true;
        stopAt = Clock::now();
        setMode(Mode::Ending, auth     ? "已取消接收。如系统授权窗口仍在，请点击取消。"
                              : replay ? "正在核对回放数据…"
                                       : "正在停止采样并恢复原驱动，请保持网线连接。");
        engine->stop();
        if (auth && service.state() == QProcess::Running && engine->src.stream < 0)
            service.terminate();
    }
    void logs()
    {
        buffer += service.readAllStandardOutput();
        while (true) {
            int end = buffer.indexOf('\n');
            if (end < 0)
                break;
            QByteArray line = buffer.left(end).trimmed();
            buffer.remove(0, end + 1);
            if (!line.startsWith("SKY "))
                continue;
            auto row = QJsonDocument::fromJson(line.mid(4)).object();
            auto e = row["event"].toString();
            result[e] = row;
            std::printf("RX %s\n", line.constData());
            std::fflush(stdout);
            if (e == "switching")
                switched = true;
            if (e == "restored")
                restored = true;
            if (e == "complete")
                complete = true;
            if (e == "failed")
                reason = row["reason"].toString();
            if (!userStop && (e == "verified" || e == "connected" || e == "switching"))
                setMode(Mode::Opening, "正在核对接收卡并加载临时驱动…");
        }
        if (buffer.size() > 16384)
            buffer.clear();
    }
    QString explain() const
    {
        if (replay)
            return reason.isEmpty() ? "回放未锁定画面或输入数据不完整。" : reason;
        if (switched && !restored)
            return "未能确认原驱动恢复。请保留网线并检查本次状态记录。";
        if (service.exitCode() == 126 || service.exitCode() == 127)
            return "未获得系统授权，可再次点击开始接收。";
        if (reason.contains("USB"))
            return "请拔出外接 MT7921 USB 网卡后重试。";
        if (reason.contains("route") || reason.contains("link"))
            return "请检查开发板 end1 的千兆有线连接。";
        if (reason.contains("wireless"))
            return "请先断开板载 Wi-Fi 连接，保留无线电开启和有线连接。";
        if (reason.contains("HDMI") || reason.contains("display"))
            return "请确认 HDMI 已连接、本地桌面已解锁。";
        if (reason.contains("MCU status 10"))
            return "采集服务未能续期，已安全停采。";
        if (reason.contains("MCU status 9"))
            return "网卡采样缓冲已满，已停采并恢复驱动。";
        if (reason.contains("MCU status 8"))
            return "采样计时中断，已停止并恢复驱动。可重试。";
        QString why = reason.isEmpty() ? "未收到完整的结束报告" : reason;
        return (restored ? QString("原驱动已恢复。") : QString()) + why;
    }
    void finalize()
    {
        timer.stop();
        engine->join();
        auto &e = *engine;
        uint64_t n = e.taken.load();
        int code = e.q.error.load();
        double elapsed = double(n) * B / 40e6;
        seconds = uint64_t(elapsed);
        const double span =
            shown > 1 ? std::chrono::duration<double>(lastPic - firstShown).count() : 0;
        double avg_fps = span > 0 ? (shown - 1) / span : 0;
        bool ok;
        if (replay) {
            if (simulation->sender.joinable())
                simulation->sender.join();
            if (simulation->error)
                reason = "离线回放失败，请使用 32 MiB 的 Q14/I14 数据。";
            ok = userStop && !simulation->error && simulation->requested &&
                 simulation->sent == n * 4 * B && shown > 0;
        } else {
            logs();
            ok = switched && restored && complete && service.exitCode() == 0 &&
                 service.exitStatus() == QProcess::NormalExit &&
                 result["complete"].toObject()["bytes"].toDouble() == double(n) * B * 4;
        }
        ok = ok && !code && e.q.tail == n;
        result["end"] = stamp();
        result["ok"] = ok;
        result["stopped_by_user"] = userStop;
        result["input_seconds"] = elapsed;
        result["chunks"] = double(n);
        result["processed"] = double(e.q.tail);
        result["error"] = code;
        result["frames"] = double(e.frames);
        result["shown"] = double(shown);
        result["colour"] = double(colour);
        result["lock_losses"] = double(e.losses);
        result["locked"] = double(e.out.published);
        result["max_picture_gap_ms"] = maxGap;
        result["fps"] = avg_fps;
        result["ahead_peak"] = double(e.a.peak);
        result["video_peak"] = double(e.q.peak);
        auto &g = e.q.final_stats;
        result["repaired"] = double(g.changed);
        result["before"] = double(g.spikes_before);
        result["after"] = double(g.spikes_after);
        auto json = QJsonDocument(result);
        QSaveFile f(path);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(json.toJson());
            f.commit();
        }
        std::printf("SESSION %s\n", json.toJson(QJsonDocument::Compact).constData());
        std::fflush(stdout);
        engine.reset();
        simulation.reset();
        session.reset();
        visibleFrame = false;
        picture = Picture{};
        rate = fps = 0;
        if (ok)
            setMode(Mode::Ready, replay
                                     ? "离线测试结束。"
                                     : QString("原驱动已恢复。采集 %1 秒，显示 %2 场，平均 %3 Hz。")
                                           .arg(elapsed, 0, 'f', 1)
                                           .arg(qulonglong(shown))
                                           .arg(avg_fps, 0, 'f', 1));
        else if (userStop && !switched && !replay && reason.isEmpty() && !n)
            setMode(Mode::Idle, "启动已取消。");
        else
            setMode(Mode::Error, explain());
        if (replay) {
            if (!ok || --rounds <= 0) {
                QCoreApplication::exit(ok ? 0 : 4);
                return;
            }
            QTimer::singleShot(350, this, [this] { start(); });
        } else if (closing)
            QTimer::singleShot(10, this, [this] { close(); });
    }
    void tick()
    {
        if (!engine)
            return;
        auto &e = *engine;
        auto now = Clock::now();
        bool done = e.finished.load();
        // A missing file can stop the sender before the first connection.
        if (replay && simulation->done && simulation->error && !done && !abortIssued) {
            abortIssued = true;
            e.abort();
        }
        uint64_t count = e.taken.load();
        if (count && started == Clock::time_point{}) {
            started = lastStats = now;
            if (!userStop)
                setMode(Mode::Search,
                        replay ? "离线回放测试，未启用网卡。" : "正在采样，等待行场同步…");
        }
        if (e.out.get(picture)) {
            if (!shown)
                firstShown = now;
            else
                maxGap = std::max(maxGap, ms(lastPic));
            ++shown;
            colour += picture.colour;
            lastPic = now;
            if (!visibleFrame && !userStop) {
                setMode(Mode::Live, replay ? "正在循环回放已保存的测试片段，未启用网卡。"
                                           : "已锁定图像。空格停止接收，双击画面切换全屏。");
            }
            visibleFrame = true;
            update(viewArea);
        } else if (visibleFrame && ms(lastPic) > 300) {
            visibleFrame = false;
            if (!userStop)
                setMode(Mode::Search, "视频同步丢失，正在等待信号恢复。");
            else
                update();
        }
        if (count && ms(lastStats) >= 500) {
            double span = ms(lastStats);
            rate = (count - samples0) * B * 4. / (1000 * span);
            fps = (shown - shown0) * 1000. / span;
            seconds = uint64_t(double(count) * B / 40e6);
            samples0 = count;
            shown0 = shown;
            lastStats = now;
            if (!isFullScreen())
                update(side);
        }
        if (!replay && mode == Mode::Auth && !userStop && ms(opened) > 90000.)
            stop();
        if (!userStop && count &&
            ((replay && ms(started) >= benchSec * 1000.) ||
             (!replay && pilotSeconds && ms(started) >= pilotSeconds * 1000.)))
            stop();
        if (!replay && !userStop && ms(lastHDMI) > 600 &&
            (mode == Mode::Live || mode == Mode::Search)) {
            lastHDMI = now;
            if (!hdmi())
                stop();
        }
        if (!replay && service.state() == QProcess::NotRunning) {
            if (!done)
                e.stop();
        }
        if (done && !userStop && !replay && service.state() == QProcess::Running &&
            mode != Mode::Ending)
            setMode(Mode::Ending, "采集已结束，正在核实原驱动和网络。");
        if (userStop && !done && !abortIssued && ms(stopAt) > 9500) {
            abortIssued = true;
            e.abort();
        }
        if (done && (replay || service.state() == QProcess::NotRunning))
            finalize();
    }
};

int main(int argc, char **argv)
try {
    umask(0077);
    check(geteuid() != 0 && getuid() == geteuid(), "run as ordinary user");
    QApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QApplication app(argc, argv);
    QCoreApplication::setApplicationName("SkyTune RK");
    QGuiApplication::setDesktopFileName("skytune-pcie");
    app.setFont(theme::font(14));
    auto args = app.arguments();
    QString arg = args.value(1);
    bool preview = arg == "--preview", bench = arg == "--replay";
    QLockFile lock(runtime() + "/skytune-rk.lock");
    lock.setStaleLockTime(0);
    if (!preview && !lock.tryLock(0)) {
        if (!bench)
            QMessageBox::information(nullptr, "SkyTune RK", "接收窗口已经打开。");
        return 5;
    }
    cpu(4);
    Station w;
    if (preview) {
        check(args.size() == 2 && app.platformName() == "offscreen", "preview uses offscreen");
        w.show();
        app.processEvents();
        check(w.grab().save("preview.png"), "save");
        check(w.windowIcon().pixmap(128).save("skytune-rk.png"), "icon");
        w.resize(w.minimumSize());
        app.processEvents();
        check(w.grab().save("compact.png"), "compact");
        return 0;
    } else if (bench) {
        check(args.size() == 5, "--replay path seconds repeat");
        w.replay = true;
        w.input = args[2];
        w.benchSec = args[3].toInt();
        w.rounds = args[4].toInt();
        check(w.benchSec >= 1 && w.benchSec <= 300 && w.rounds >= 1 && w.rounds <= 6, "duration");
        w.path = runtime() + "/skytune-rk-replay.json";
        QTimer::singleShot(100, &w, [&] { w.start(); });
    } else if (arg == "--pilot") {
        w.pilotSeconds = args.value(2).toInt();
        check(args.size() == 3 && w.pilotSeconds >= 5 && w.pilotSeconds <= 180, "pilot seconds");
        w.setMode(Mode::Idle,
                  QString("试运行，开始后最多采集 %1 秒，也可随时点击停止。").arg(w.pilotSeconds));
    } else
        check(args.size() == 1, "invalid option");
    w.show();
    return app.exec();
} catch (const std::exception &e) {
    std::fprintf(stderr, "SkyTune RK: %s\n", e.what());
    return 1;
}
