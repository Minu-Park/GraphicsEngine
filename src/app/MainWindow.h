#pragma once

#include <QMainWindow>

namespace MQIT
{
class GraphicsWidget;
}
class GraphicsEngine;
class QPushButton;

/**
 * @brief GraphicsEngine의 2D 우선 경로를 검증하기 위한 샘플 메인 윈도우다.
 *
 * @details
 * 이후 범용 뉴위젯으로 정리하기 전에 MQIT의 기존 2D 이미지 뷰 기능을 로컬 프로젝트 내부에서 동일하게
 * 재현하는지 확인하는 용도로 사용한다.
 */
class MainWindow final : public QMainWindow
{
    Q_OBJECT

public:
    /**
     * @brief 샘플 UI와 GraphicsEngine을 초기화한다.
     *
     * @param parent
     * Qt 부모 위젯이다. 일반적인 단독 실행에서는 null을 사용한다.
     */
    explicit MainWindow(QWidget* parent = nullptr);

private:
    /**
     * @brief 메인 윈도우 내부 Qt 레이아웃과 제어 버튼을 만든다.
     */
    void buildUi();

    /**
     * @brief MQIT 2D 이미지 뷰 검증용 합성 이미지를 생성한다.
     *
     * @return
     * 그라디언트, 피크, 결손 영역이 섞인 Grayscale16 테스트 이미지다.
     */
    QImage createSyntheticImage() const;

private:
    GraphicsEngine* m_graphicsWidget = nullptr;
    QPushButton* m_reloadButton = nullptr;
};
