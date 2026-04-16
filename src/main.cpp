#include "app/MainWindow.h"

#include <QApplication>
#include <QSurfaceFormat>

#include <QVTKOpenGLNativeWidget.h>

/**
 * @brief Qt 애플리케이션을 시작하고 GraphicsWidget 샘플 메인 윈도우를 실행한다.
 *
 * @param argc
 * 명령행 인자 개수다.
 *
 * @param argv
 * 명령행 인자 문자열 배열이다.
 *
 * @return
 * Qt 이벤트 루프 종료 코드를 반환한다.
 */
int main(int argc, char* argv[])
{
    QSurfaceFormat::setDefaultFormat(QVTKOpenGLNativeWidget::defaultFormat());

    QApplication app(argc, argv);

    MainWindow window;
    window.show();

    return app.exec();
}
