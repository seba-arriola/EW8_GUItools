/* Ver include/ewguiqt/boot.h. */
#include "ewguiqt/boot.h"

#include <cerrno>
#include <clocale>
#include <csignal>
#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <QApplication>
#include <QByteArray>
#include <QDialog>
#include <QImageReader>
#include <QPalette>
#include <QSocketNotifier>
#include <QStyle>
#include <QStyleFactory>
#include <QVariant>
#include <QWidget>

namespace {

volatile sig_atomic_t g_sigFd[2] = { -1, -1 };

void unixSignalHandler(int)
{
    const int saved = errno;
    const char b = 1;
    const int fd = static_cast<int>(g_sigFd[0]);
    if (fd >= 0) {
        ssize_t unused = ::write(fd, &b, 1);
        (void)unused;
    }
    errno = saved;
}

void setNonBlockCloexec(int fd)
{
    const int fl = ::fcntl(fd, F_GETFL, 0);
    if (fl >= 0)
        ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    const int fdfl = ::fcntl(fd, F_GETFD, 0);
    if (fdfl >= 0)
        ::fcntl(fd, F_SETFD, fdfl | FD_CLOEXEC);
}

} /* namespace */

namespace ewguiqt {

int boot(int argc, char **argv, const BootOptions &opts,
         const std::function<int(QApplication &, const QStringList &)> &gui)
{
    /* Antes de Qt: el locale del sistema para los mensajes, el numerico a C
     * para que strtod/sscanf de la capa C no lean "3,38". */
    setlocale(LC_ALL, "");
    setlocale(LC_NUMERIC, "C");

    if (!opts.app_name.isEmpty())
        QApplication::setApplicationName(opts.app_name);

    QStringList args;
    args.reserve(argc);
    for (int i = 0; i < argc; ++i)
        args << QString::fromLocal8Bit(argv[i]);

    /* Flags headless ANTES de QApplication: no requieren DISPLAY ni plugin de
     * plataforma (asi `--print-config` corre en un servidor). */
    for (const HeadlessCommand &cmd : opts.headless) {
        if (args.size() >= 2 && args.at(1) == cmd.flag)
            return cmd.run(args.mid(2));
    }

    QApplication app(argc, argv);
    /* Qt puede re-aplicar el locale del sistema al construir la app. */
    setlocale(LC_NUMERIC, "C");
    /* Estilo Fusion uniforme en todos los modulos Qt (docs/QT-COMMON.md) y
     * copia de la paleta clara estandar para restaurarla al salir de oscuro. */
    if (QStyle *fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app.setStyle(fusion);
        app.setPalette(fusion->standardPalette());
    }
    app.setProperty("ewguiqt_light_palette", QVariant::fromValue(app.palette()));
    /* Qt6 limita QImageReader a 128 MB por defecto; 1 GB permite mapas 2:1 grandes. */
    QImageReader::setAllocationLimit(1024);
    if (!opts.app_name.isEmpty())
        app.setApplicationDisplayName(opts.app_name);

    /* Cierre limpio ante SIGINT/SIGTERM via socketpair + QSocketNotifier. */
    QSocketNotifier *sigNotifier = nullptr;
    struct sigaction oldInt{}, oldTerm{};
    bool intInstalled = false;
    bool termInstalled = false;
    int fds[2] = { -1, -1 };
    if (::socketpair(AF_UNIX, SOCK_STREAM, 0, fds) == 0) {
        setNonBlockCloexec(fds[0]);
        setNonBlockCloexec(fds[1]);
        g_sigFd[0] = fds[0];
        g_sigFd[1] = fds[1];
        struct sigaction sa{};
        sa.sa_handler = unixSignalHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        if (::sigaction(SIGINT, &sa, &oldInt) == 0)
            intInstalled = true;
        if (::sigaction(SIGTERM, &sa, &oldTerm) == 0)
            termInstalled = true;
        if (intInstalled || termInstalled) {
            sigNotifier = new QSocketNotifier(fds[1],
                                              QSocketNotifier::Read, &app);
            QObject::connect(sigNotifier, &QSocketNotifier::activated, &app,
                             [&app, sigNotifier]() {
                sigNotifier->setEnabled(false);
                char buf[64];
                const int rfd = static_cast<int>(g_sigFd[1]);
                while (rfd >= 0 && ::read(rfd, buf, sizeof(buf)) > 0) {}
                app.setProperty("ewguiqt_signal_quit", true);
                for (int guard = 0; guard < 16; ++guard) {
                    QWidget *mw = QApplication::activeModalWidget();
                    if (!mw)
                        break;
                    if (auto *dlg = qobject_cast<QDialog *>(mw))
                        dlg->reject();
                    else
                        mw->close();
                }
                QApplication::closeAllWindows();
                app.quit();
                sigNotifier->setEnabled(true);
            });
        }
    }

    const int rc = gui(app, args);

    if (intInstalled)
        ::sigaction(SIGINT, &oldInt, nullptr);
    if (termInstalled)
        ::sigaction(SIGTERM, &oldTerm, nullptr);
    /* Desregistrar el fd de Qt ANTES de cerrarlo. */
    if (sigNotifier) {
        sigNotifier->setEnabled(false);
        delete sigNotifier;
        sigNotifier = nullptr;
    }
    if (g_sigFd[0] >= 0) {
        ::close(static_cast<int>(g_sigFd[0]));
        g_sigFd[0] = -1;
    }
    if (g_sigFd[1] >= 0) {
        ::close(static_cast<int>(g_sigFd[1]));
        g_sigFd[1] = -1;
    }
    return rc;
}

} /* namespace ewguiqt */
