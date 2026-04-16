#pragma once

/**
 * @brief GraphicsWidget이 지원하는 기본 표시 모드를 정의한다.
 *
 * @details
 * TwoD는 정규 격자 기반 데이터를 2D 이미지처럼 표시할 때 사용하고,
 * ThreeD는 동일 데이터를 표면 메쉬로 변환해 입체적으로 표시할 때 사용한다.
 */
enum class GraphicsViewMode
{
    TwoD,
    ThreeD
};
