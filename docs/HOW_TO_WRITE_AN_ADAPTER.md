# How to Write an Adapter for GraphicsEngine

`GraphicsEngine` provides a template-based abstract adapter interface to map raw sensor data formats into its internal neutral 3D scene data type (`GraphicsScene3D`).

By utilizing C++ Compile-Time Polymorphism (CRTP), you can build zero-overhead adapters for your proprietary camera or sensor SDKs.

---

## 1. The Adapter Template Contract

The base template is defined in [`Scene3DAdapter.h`](../src/engine/adapters/Scene3DAdapter.h):

```cpp
template <typename Derived, typename Source>
class Scene3DAdapter
{
public:
    [[nodiscard]] std::optional<GraphicsScene3D> convert(
        const Source& source,
        const GraphicsScene3DRequest& request) const
    {
        // Dispatches to your subclass implementation at compile-time
        return static_cast<const Derived&>(*this).convertScene3D(source, request);
    }
};
```

---

## 2. Implementing Your Adapter (Overriding)

To write an adapter for a custom source data structure `MySensorFrame`, follow these steps:

### A. Inherit from `Scene3DAdapter`
Your subclass must inherit from `Scene3DAdapter` using itself as the first template parameter (CRTP) and your source data structure as the second.

### B. Implement `convertScene3D`
Implement a `private` or `public` method `convertScene3D` with the signature shown below. If `private`, you must declare `friend class Scene3DAdapter<Derived, Source>;`.

### Example Code

```cpp
#pragma once

#include "engine/adapters/Scene3DAdapter.h"
#include "engine/GraphicsSceneTypes.h" // Contains GraphicsScene3D and GraphicsScene3DRequest

// Forward declare your sensor-specific data structures
struct MySensorFrame {
    int width;
    int height;
    float* depthData; // mm
    uint8_t* intensityData;
};

class MySensorScene3DAdapter final
    : public Scene3DAdapter<MySensorScene3DAdapter, MySensorFrame>
{
public:
    MySensorScene3DAdapter() = default;
    ~MySensorScene3DAdapter() = default;

    // Bring the base convert method into scope
    using Scene3DAdapter<MySensorScene3DAdapter, MySensorFrame>::convert;

private:
    friend class Scene3DAdapter<MySensorScene3DAdapter, MySensorFrame>;

    [[nodiscard]] std::optional<GraphicsScene3D> convertScene3D(
        const MySensorFrame& frame,
        const GraphicsScene3DRequest& request) const
    {
        if (frame.width <= 0 || frame.height <= 0 || frame.depthData == nullptr)
        {
            return std::nullopt;
        }

        RangeFrame rangeFrame;
        rangeFrame.width = frame.width;
        rangeFrame.height = frame.height;
        rangeFrame.sensorType = "MyCustomSensor";
        
        // Populate rangeFrame.zValues, rangeFrame.xValues, rangeFrame.yValues, etc.
        // based on the request settings (e.g., request.content)

        GraphicsScene3D scene;
        scene.content = GraphicsScene3DContent::RangeFrame;
        scene.rangeFrame = std::move(rangeFrame);
        scene.meta.sourceName = "MyCustomSensor";

        return scene;
    }
};
```

---

## 3. Best Practices

1. **Avoid Hard Coupling in GraphicsEngine**: Keep this adapter class source file inside your specific hardware module folder (`modules/MySensor/`).
2. **Conditional Compilation**: Add target-check logic to your module's `CMakeLists.txt` so it only compiles the adapter files when `GraphicsEngine` is present:
   ```cmake
   if(TARGET GraphicsEngine)
       target_sources(MySensorPrivate PRIVATE MySensorScene3DAdapter.cpp)
       target_link_libraries(MySensorPrivate PRIVATE GraphicsEngine::GraphicsEngine)
   endif()
   ```
3. **Use OpenMP**: For dense 3D point cloud transformation, take advantage of OpenMP (if enabled in `GraphicsEngine` compiler options) to process row conversions in parallel.
