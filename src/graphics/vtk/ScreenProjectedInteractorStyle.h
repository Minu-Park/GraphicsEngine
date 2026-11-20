#pragma once

/**
 * @file ScreenProjectedInteractorStyle.h
 * @brief Trackball style that keeps pointer gestures consistent with a screen projection.
 *
 * @details `VtkViewWidget::setSurfaceScreenTransform` installs a camera
 *          `UserTransform`, which VTK concatenates into the projection matrix.
 *          The image is therefore rotated or reflected after view space, and a
 *          pointer gesture the user sees in the displayed orientation is not the
 *          raw display delta `vtkInteractorStyleTrackballCamera` assumes.
 *          Orbit and spin re-enter untransformed display space before they touch
 *          the camera, so the grabbed content follows the pointer in every
 *          displayed orientation. Pan and dolly convert real window positions
 *          through the composite projection and stay as they are; reflecting
 *          their input would move the scene against the pointer.
 */

#include "graphics/vtk/ScreenProjection.h"

#include <vtkCamera.h>
#include <vtkInteractorStyleTrackballCamera.h>
#include <vtkRenderer.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>

#include <cmath>

class ScreenProjectedInteractorStyle final : public vtkInteractorStyleTrackballCamera
{
public:
    /**
     * @brief Allocates the style.
     * @details Defined inline because this class is header-only; the
     *          out-of-line body `vtkStandardNewMacro` emits would violate the
     *          one-definition rule across translation units.
     */
    static ScreenProjectedInteractorStyle* New()
    {
        auto* style = new ScreenProjectedInteractorStyle;
        style->InitializeObjectBase();
        return style;
    }
    vtkTypeMacro(ScreenProjectedInteractorStyle, vtkInteractorStyleTrackballCamera);

    /** @brief Applies the screen projection that pointer gestures must undo. */
    void setScreenProjection(const GraphicsScreenProjection::Transform& transform)
    {
        projection = transform;
    }
    [[nodiscard]] const GraphicsScreenProjection::Transform& screenProjection() const noexcept
    {
        return projection;
    }

    void Rotate() override
    {
        if (this->CurrentRenderer == nullptr || this->Interactor == nullptr) return;
        if (projection.isIdentity())
        {
            Superclass::Rotate();
            return;
        }

        const int* size = this->CurrentRenderer->GetRenderWindow()->GetSize();
        const int* current = this->Interactor->GetEventPosition();
        const int* last = this->Interactor->GetLastEventPosition();
        const auto delta = GraphicsScreenProjection::displayedDeltaToUntransformed(
            projection, current[0] - last[0], current[1] - last[1], size[0], size[1]);
        RotateByUntransformedDelta(delta.x, delta.y);
    }

    void Spin() override
    {
        if (this->CurrentRenderer == nullptr || this->Interactor == nullptr) return;
        if (projection.isIdentity())
        {
            Superclass::Spin();
            return;
        }

        // Spin compares the angle of both pointer positions about the viewport
        // center, so the center must stay fixed under the inverse.
        const int* size = this->CurrentRenderer->GetRenderWindow()->GetSize();
        double* center = this->CurrentRenderer->GetCenter();
        const int* current = this->Interactor->GetEventPosition();
        const int* last = this->Interactor->GetLastEventPosition();
        const auto now = GraphicsScreenProjection::displayedPointToUntransformed(
            projection, current[0], current[1], center[0], center[1], size[0], size[1]);
        const auto before = GraphicsScreenProjection::displayedPointToUntransformed(
            projection, last[0], last[1], center[0], center[1], size[0], size[1]);
        const double newAngle = std::atan2(now.y - center[1], now.x - center[0]) * 180.0 / 3.14159265358979323846;
        const double oldAngle = std::atan2(before.y - center[1], before.x - center[0]) * 180.0 / 3.14159265358979323846;

        auto* camera = this->CurrentRenderer->GetActiveCamera();
        // The inverse already carries the reflection: a mirrored pointer angle
        // difference negates itself once, so no extra sign belongs here.
        camera->Roll(newAngle - oldAngle);
        camera->OrthogonalizeViewUp();
        this->Interactor->Render();
    }

protected:
    ScreenProjectedInteractorStyle() = default;
    ~ScreenProjectedInteractorStyle() override = default;

private:
    /** @brief Applies orbit from a delta already expressed in untransformed display pixels. */
    void RotateByUntransformedDelta(const double dx, const double dy)
    {
        const int* size = this->CurrentRenderer->GetRenderWindow()->GetSize();
        if (size[0] <= 0 || size[1] <= 0) return;

        auto* camera = this->CurrentRenderer->GetActiveCamera();
        camera->Azimuth(dx * (-20.0 / size[0]) * this->MotionFactor);
        camera->Elevation(dy * (-20.0 / size[1]) * this->MotionFactor);
        camera->OrthogonalizeViewUp();

        if (this->AutoAdjustCameraClippingRange)
        {
            this->CurrentRenderer->ResetCameraClippingRange();
        }
        if (this->Interactor->GetLightFollowCamera())
        {
            this->CurrentRenderer->UpdateLightsGeometryToFollowCamera();
        }
        this->Interactor->Render();
    }

    GraphicsScreenProjection::Transform projection;

    ScreenProjectedInteractorStyle(const ScreenProjectedInteractorStyle&) = delete;
    void operator=(const ScreenProjectedInteractorStyle&) = delete;
};
