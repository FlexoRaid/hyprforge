cd /home/jonatan/hyprforge
cmake -S . -B build -G Ninja
cmake --build build
sudo cmake --install build#include <QApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>
#include <QWebChannel>
#include <QWebEnginePage>
#include <QWebEngineView>
#include <functional>
#include <unistd.h>

class ConfigBridge : public QObject
{
    Q_OBJECT

public:
    explicit ConfigBridge(QObject *parent = nullptr)
        : QObject(parent),
          home(QDir::homePath()),
          prefs("hyprforge", "hyprforge")
    {
        backupDir = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + "/hyprforge/backups";
        QDir().mkpath(backupDir);
    }

    Q_INVOKABLE QString getSettings()
    {
        return dump(QJsonObject{
            {"home", home},
            {"theme", prefs.value("theme", "dark").toString()},
            {"repoPath", repoPath()},
            {"backupDir", backupDir}});
    }

    Q_INVOKABLE void setTheme(const QString &theme)
    {
        prefs.setValue("theme", theme);
    }

    Q_INVOKABLE QString setRepoPath(const QString &path)
    {
        QString p = path.trimmed();
        if (p.startsWith("~"))
            p = home + p.mid(1);
        p = QDir::cleanPath(p);
        if (!allowed(p) || !QDir(p).exists())
            return dump(fail("Ordner existiert nicht oder liegt außerhalb des Home-Verzeichnisses"));
        prefs.setValue("repoPath", p);
        return dump(QJsonObject{{"ok", true}, {"repoPath", p}});
    }

    Q_INVOKABLE QString overview()
    {
        QJsonObject o;
        o["version"] = run("hyprctl", {"version", "-j"});
        o["errors"] = run("hyprctl", {"configerrors"});
        o["files"] = collect();
        o["dirs"] = dirs();
        return dump(o);
    }

    Q_INVOKABLE QString version()
    {
        return dump(run("hyprctl", {"version", "-j"}));
    }

    Q_INVOKABLE QString reload()
    {
        QJsonObject r = run("hyprctl", {"reload"});
        QJsonObject e = run("hyprctl", {"configerrors"});
        r["errors"] = e.value("out");
        return dump(r);
    }

    Q_INVOKABLE QString configErrors()
    {
        return dump(run("hyprctl", {"configerrors"}));
    }

    Q_INVOKABLE QString clients()
    {
        return dump(run("hyprctl", {"clients", "-j"}));
    }

    Q_INVOKABLE QString monitors()
    {
        return dump(run("hyprctl", {"monitors", "-j"}));
    }

    Q_INVOKABLE QString listFiles()
    {
        return dumpArray(collect());
    }

    Q_INVOKABLE QString hyprFiles()
    {
        QJsonArray arr;
        QSet<QString> seen;
        static const QRegularExpression sourceRe("^\\s*source\\s*=\\s*([^#]+?)\\s*(?:#.*)?$");
        std::function<void(const QString &)> visit;
        visit = [&](const QString &path) {
            QFileInfo fi(path);
            if (!fi.exists() || !fi.isFile())
                return;
            const QString key = fi.canonicalFilePath();
            if (seen.contains(key))
                return;
            seen.insert(key);
            QFile f(key);
            if (!f.open(QIODevice::ReadOnly))
                return;
            const QString content = QString::fromUtf8(f.readAll());
            arr.append(QJsonObject{
                {"path", fi.absoluteFilePath()},
                {"name", fi.fileName()},
                {"content", content}});
            const QStringList lines = content.split('\n');
            for (const QString &line : lines) {
                const QRegularExpressionMatch m = sourceRe.match(line);
                if (!m.hasMatch())
                    continue;
                const QString target = expand(m.captured(1), fi.absolutePath());
                if (target.contains('*') || target.contains('?')) {
                    const QFileInfo pattern(target);
                    const QStringList names = QDir(pattern.absolutePath()).entryList({pattern.fileName()}, QDir::Files, QDir::Name);
                    for (const QString &n : names)
                        visit(pattern.absolutePath() + "/" + n);
                } else {
                    visit(target);
                }
            }
        };
        visit(home + "/.config/hypr/hyprland.conf");
        return dumpArray(arr);
    }

    Q_INVOKABLE QString readFile(const QString &path)
    {
        const QString p = resolve(path);
        if (!allowed(p))
            return dump(fail("Zugriff außerhalb des Home-Verzeichnisses verweigert"));
        QFile f(p);
        if (!f.exists())
            return dump(QJsonObject{{"ok", true}, {"exists", false}, {"content", QString()}});
        if (f.size() > 2 * 1024 * 1024)
            return dump(fail("Datei ist größer als 2 MB"));
        if (!f.open(QIODevice::ReadOnly))
            return dump(fail(f.errorString()));
        const QByteArray data = f.readAll();
        if (data.contains('\0'))
            return dump(fail("Binärdateien können nicht bearbeitet werden"));
        return dump(QJsonObject{{"ok", true}, {"exists", true}, {"content", QString::fromUtf8(data)}});
    }

    Q_INVOKABLE QString saveFile(const QString &path, const QString &content)
    {
        const QString p = resolve(path);
        if (!allowed(p))
            return dump(fail("Zugriff außerhalb des Home-Verzeichnisses verweigert"));
        const QFileInfo fi(p);
        const bool existed = fi.exists();
        const QFile::Permissions perms = fi.permissions();
        QString backup;
        if (existed) {
            backup = makeBackup(p);
            if (backup.isEmpty())
                return dump(fail("Backup konnte nicht erstellt werden. Speichern wurde abgebrochen."));
        }
        QDir().mkpath(fi.absolutePath());
        QSaveFile f(p);
        if (!f.open(QIODevice::WriteOnly))
            return dump(fail(f.errorString()));
        f.write(content.toUtf8());
        if (!f.commit())
            return dump(fail(f.errorString()));
        if (existed)
            QFile::setPermissions(p, perms);
        return dump(QJsonObject{{"ok", true}, {"backup", backup}});
    }

    Q_INVOKABLE QString listBackups()
    {
        QJsonArray arr;
        const QFileInfoList entries = QDir(backupDir).entryInfoList(QDir::Files, QDir::Name | QDir::Reversed);
        for (const QFileInfo &fi : entries) {
            const int i = fi.fileName().indexOf("__");
            if (i < 0)
                continue;
            const QDateTime t = QDateTime::fromString(fi.fileName().left(15), "yyyyMMdd-HHmmss");
            arr.append(QJsonObject{
                {"name", fi.fileName()},
                {"path", QUrl::fromPercentEncoding(fi.fileName().mid(i + 2).toLatin1())},
                {"time", t.toString(Qt::ISODate)},
                {"size", fi.size()}});
        }
        return dumpArray(arr);
    }

    Q_INVOKABLE QString readBackup(const QString &name)
    {
        if (name.contains('/'))
            return dump(fail("Ungültiger Backup-Name"));
        QFile f(backupDir + "/" + name);
        if (!f.open(QIODevice::ReadOnly))
            return dump(fail(f.errorString()));
        return dump(QJsonObject{{"ok", true}, {"content", QString::fromUtf8(f.readAll())}});
    }

    Q_INVOKABLE QString restoreBackup(const QString &name)
    {
        if (name.contains('/'))
            return dump(fail("Ungültiger Backup-Name"));
        const int i = name.indexOf("__");
        if (i < 0)
            return dump(fail("Ungültiger Backup-Name"));
        QFile f(backupDir + "/" + name);
        if (!f.open(QIODevice::ReadOnly))
            return dump(fail(f.errorString()));
        const QString original = QUrl::fromPercentEncoding(name.mid(i + 2).toLatin1());
        return saveFile(original, QString::fromUtf8(f.readAll()));
    }

    Q_INVOKABLE QString backupAll()
    {
        int count = 0;
        const QJsonArray files = collect();
        for (const QJsonValue &v : files) {
            const QJsonObject o = v.toObject();
            if (o.value("group").toString() == "Dotfiles-Repo" || !o.value("exists").toBool())
                continue;
            const QString p = resolve(o.value("path").toString());
            if (allowed(p) && !makeBackup(p).isEmpty())
                ++count;
        }
        return dump(QJsonObject{{"ok", true}, {"count", count}});
    }

    Q_INVOKABLE QString gitStatus()
    {
        const QString rp = repoPath();
        QJsonObject o;
        o["path"] = rp;
        o["exists"] = QDir(rp).exists();
        if (!QDir(rp).exists())
            return dump(o);
        o["status"] = git({"status", "--short", "--branch"});
        o["log"] = git({"log", "--oneline", "-n", "8"});
        return dump(o);
    }

    Q_INVOKABLE QString gitDiff()
    {
        QJsonObject r = git({"diff", "--no-ext-diff", "--no-color", "HEAD"});
        if (!r.value("ok").toBool())
            r = git({"diff", "--no-ext-diff", "--no-color"});
        QString out = r.value("out").toString();
        if (out.size() > 400000) {
            out.truncate(400000);
            out += "\n… Ausgabe gekürzt";
            r["out"] = out;
        }
        return dump(r);
    }

    Q_INVOKABLE QString gitCommit(const QString &message, bool push)
    {
        const QString msg = message.trimmed();
        if (msg.isEmpty())
            return dump(fail("Commit-Nachricht fehlt"));
        QJsonArray steps;
        auto step = [&](const QString &label, const QJsonObject &r) {
            QJsonObject s = r;
            s["label"] = label;
            steps.append(s);
            return r.value("ok").toBool();
        };
        bool ok = step("git add -A", git({"add", "-A"})) && step("git commit", git({"commit", "-m", msg}));
        if (ok && push)
            ok = step("git push", git({"push"}, 90000));
        return dump(QJsonObject{{"ok", ok}, {"steps", steps}});
    }

private:
    QString home;
    QString backupDir;
    QSettings prefs;

    static QString dump(const QJsonObject &o)
    {
        return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
    }

    static QString dumpArray(const QJsonArray &a)
    {
        return QString::fromUtf8(QJsonDocument(a).toJson(QJsonDocument::Compact));
    }

    static QJsonObject fail(const QString &message)
    {
        return QJsonObject{{"ok", false}, {"error", message}};
    }

    bool allowed(const QString &path) const
    {
        return QDir::cleanPath(path).startsWith(home + "/");
    }

    QString resolve(const QString &path) const
    {
        const QFileInfo fi(path);
        return fi.exists() ? fi.canonicalFilePath() : QDir::cleanPath(fi.absoluteFilePath());
    }

    QString expand(QString p, const QString &base) const
    {
        p = p.trimmed();
        if (p.startsWith("~"))
            p = home + p.mid(1);
        p.replace("$HOME", home);
        return QDir::isAbsolutePath(p) ? p : QDir(base).absoluteFilePath(p);
    }

    QString repoPath()
    {
        const QString p = prefs.value("repoPath").toString();
        if (!p.isEmpty())
            return p;
        for (const QString &c : {home + "/dotfiles", home + "/.dotfiles", home + "/.config"}) {
            if (QFileInfo::exists(c + "/.git"))
                return c;
        }
        return home + "/dotfiles";
    }

    QString serpantinumDir() const
    {
        for (const QString &n : {"serpantinum", "Serpantinum"}) {
            const QString p = home + "/.config/" + n;
            if (QDir(p).exists())
                return p;
        }
        return home + "/.config/serpantinum";
    }

    QProcessEnvironment environment() const
    {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("GIT_TERMINAL_PROMPT", "0");
        if (!env.contains("XDG_RUNTIME_DIR"))
            env.insert("XDG_RUNTIME_DIR", "/run/user/" + QString::number(getuid()));
        if (!env.contains("HYPRLAND_INSTANCE_SIGNATURE")) {
            const QDir d(env.value("XDG_RUNTIME_DIR") + "/hypr");
            const QFileInfoList instances = d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
            if (!instances.isEmpty())
                env.insert("HYPRLAND_INSTANCE_SIGNATURE", instances.first().fileName());
        }
        return env;
    }

    QJsonObject run(const QString &program, const QStringList &args, const QString &workDir = QString(), int timeoutMs = 20000) const
    {
        QJsonObject r{{"ok", false}, {"code", -1}, {"out", QString()}, {"err", QString()}};
        QProcess p;
        p.setProcessEnvironment(environment());
        if (!workDir.isEmpty())
            p.setWorkingDirectory(workDir);
        p.start(program, args);
        if (!p.waitForStarted(5000)) {
            r["err"] = program + " konnte nicht gestartet werden: " + p.errorString();
            return r;
        }
        if (!p.waitForFinished(timeoutMs)) {
            p.kill();
            p.waitForFinished(2000);
            r["err"] = program + ": Zeitüberschreitung";
            return r;
        }
        r["code"] = p.exitCode();
        r["ok"] = p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0;
        r["out"] = QString::fromUtf8(p.readAllStandardOutput());
        r["err"] = QString::fromUtf8(p.readAllStandardError());
        return r;
    }

    QJsonObject git(const QStringList &args, int timeoutMs = 30000)
    {
        return run("git", QStringList{"-C", repoPath()} + args, QString(), timeoutMs);
    }

    QString makeBackup(const QString &path)
    {
        const QFileInfo fi(path);
        if (!fi.exists() || !fi.isFile())
            return QString();
        const QString suffix = QString::fromLatin1(QUrl::toPercentEncoding(fi.canonicalFilePath()));
        const QString name = QDateTime::currentDateTime().toString("yyyyMMdd-HHmmss-zzz") + "__" + suffix;
        if (!QFile::copy(path, backupDir + "/" + name))
            return QString();
        const QStringList all = QDir(backupDir).entryList({"*__" + suffix}, QDir::Files, QDir::Name | QDir::Reversed);
        for (int i = 50; i < all.size(); ++i)
            QFile::remove(backupDir + "/" + all.at(i));
        return name;
    }

    void scan(const QString &dir, int depth, int &count, const std::function<void(const QString &)> &add) const
    {
        static const QSet<QString> binary = {"png", "jpg", "jpeg", "gif", "webp", "ico", "bmp", "ttf", "otf", "woff", "woff2",
                                             "so", "zip", "gz", "xz", "tar", "mp3", "mp4", "webm", "ogg", "wav", "pdf", "o", "a",
                                             "bin", "qmlc", "jsc", "pyc"};
        if (depth > 6 || count > 400)
            return;
        const QFileInfoList entries = QDir(dir).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden, QDir::DirsFirst | QDir::Name);
        for (const QFileInfo &e : entries) {
            if (e.isDir()) {
                if (e.fileName() == ".git" || e.fileName() == "node_modules")
                    continue;
                scan(e.absoluteFilePath(), depth + 1, count, add);
            } else if (e.size() <= 1048576 && !binary.contains(e.suffix().toLower())) {
                add(e.absoluteFilePath());
                ++count;
            }
        }
    }

    QJsonArray collect()
    {
        QJsonArray out;
        QSet<QString> seen;
        auto add = [&](const QString &path, const QString &group) {
            const QFileInfo fi(path);
            const QString key = fi.exists() ? fi.canonicalFilePath() : fi.absoluteFilePath();
            if (seen.contains(key))
                return;
            seen.insert(key);
            out.append(QJsonObject{
                {"path", fi.absoluteFilePath()},
                {"name", fi.fileName()},
                {"group", group},
                {"exists", fi.exists()},
                {"modified", fi.exists() ? fi.lastModified().toString(Qt::ISODate) : QString()},
                {"size", fi.exists() ? fi.size() : 0}});
        };
        auto scanInto = [&](const QString &dir, const QString &group) {
            int count = 0;
            scan(dir, 0, count, [&](const QString &p) { add(p, group); });
        };

        const QString hypr = home + "/.config/hypr";
        for (const QString &n : {"hyprland.conf", "hypridle.conf", "hyprlock.conf"})
            add(hypr + "/" + n, "Hyprland");
        const QJsonArray sourced = QJsonDocument::fromJson(hyprFiles().toUtf8()).array();
        for (const QJsonValue &v : sourced)
            add(v.toObject().value("path").toString(), "Hyprland");
        scanInto(hypr, "Hyprland");

        scanInto(serpantinumDir(), "Serpantinum");

        scanInto(home + "/.config/kitty", "Terminal & Tools");
        scanInto(home + "/.config/fastfetch", "Terminal & Tools");
        for (const QString &n : {".config/fish/config.fish", ".config/starship.toml", ".bashrc", ".zshrc"}) {
            const QString p = home + "/" + n;
            if (QFileInfo::exists(p))
                add(p, "Terminal & Tools");
        }

        const QString repo = repoPath();
        if (repo != home + "/.config")
            scanInto(repo, "Dotfiles-Repo");
        return out;
    }

    QJsonArray dirs()
    {
        QJsonArray out;
        auto entry = [&](const QString &label, const QString &path) {
            const QFileInfo fi(path);
            QDateTime newest;
            int files = 0;
            int count = 0;
            scan(path, 0, count, [&](const QString &f) {
                const QDateTime t = QFileInfo(f).lastModified();
                if (!newest.isValid() || t > newest)
                    newest = t;
                ++files;
            });
            QString modified;
            if (newest.isValid())
                modified = newest.toString(Qt::ISODate);
            else if (fi.exists())
                modified = fi.lastModified().toString(Qt::ISODate);
            out.append(QJsonObject{
                {"label", label},
                {"path", path},
                {"exists", fi.exists()},
                {"files", files},
                {"modified", modified}});
        };
        entry("Serpantinum", serpantinumDir());
        entry("Dotfiles-Repo", repoPath());
        return out;
    }
};

int main(int argc, char *argv[])
{
    QCoreApplication::setAttribute(Qt::AA_ShareOpenGLContexts);
    QApplication app(argc, argv);
    app.setApplicationName("hyprforge");
    app.setApplicationDisplayName("HyprForge");
    app.setOrganizationName("hyprforge");
    app.setDesktopFileName("hyprforge");
    app.setWindowIcon(QIcon::fromTheme("hyprforge", QIcon::fromTheme("preferences-system")));

    QWebEngineView view;
    auto *bridge = new ConfigBridge(&view);
    auto *channel = new QWebChannel(&view);
    channel->registerObject("bridge", bridge);

    view.page()->setWebChannel(channel);
    view.page()->setBackgroundColor(QColor("#0c1113"));
    view.setWindowTitle("HyprForge");
    view.resize(1360, 860);
    view.setUrl(QUrl("qrc:/resources/index.html"));
    view.show();

    return app.exec();
}

#include "main.moc"
