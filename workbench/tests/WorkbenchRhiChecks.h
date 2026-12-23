#pragma once

class QApplication;

namespace ge::workbench::tests {

// Native RHI Workbench checks. Each returns a process exit code and runs its
// own bounded event loop; callers must not have entered QApplication::exec().
int verifyRhiNative(QApplication& app);
int verifyPointSizeUploadReuse(QApplication& app);
int verifyRangePick(QApplication& app, bool surface, bool pixelGrid = false);
int verifyScalarImagePick(QApplication& app, bool signedCodes);

} // namespace ge::workbench::tests
