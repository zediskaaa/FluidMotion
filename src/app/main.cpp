#include "MainWindow.h"
#include "Theme.h"

#include <QFileInfo>
#include <QMessageBox>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName("FluidMotion");
    QApplication::setApplicationName("FluidMotion");
    QApplication::setApplicationVersion(FLUIDMOTION_VERSION);
    QApplication::setWindowIcon(QIcon(":/resources/app.png"));
    theme::apply(app);
    // Frames are processed in parallel, so OpenCV must not split single frames as well.
    cv::setNumThreads(1);
    av_log_set_level(AV_LOG_FATAL);

    if (fm::findFfprobe().isEmpty()) {
        QMessageBox::critical(nullptr, "FluidMotion", QObject::tr("ffprobe.exe is missing from the FluidMotion folder.\n\nReinstall FluidMotion to restore it. "
            "If you built FluidMotion yourself, run scripts\\build.ps1 again."));
        return 1;
    }
    fm::cleanStaleTemporaryFiles();

    MainWindow window;
    window.show();
    QStringList files;
    for (const QString& a : app.arguments().mid(1))
        if (QFileInfo(a).isFile()) files << QFileInfo(a).absoluteFilePath();
    window.openFiles(files);
    return app.exec();
}
