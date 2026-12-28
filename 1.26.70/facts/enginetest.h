#pragma once
// Where gdk\tools\enginetest.cpp finds things in 1.26.70.3 (RVA) and in the objects it makes up.
#define TEST_IMPORT_NAMES 0 // the image's import slots hold their names (an exe from disk)
constexpr uint32_t kTestImports[] = {0x10CCEA28, 0x10CCE9F0, 0x10CCEA08, 0x10CCEBA0, 0x10CCEAC0}; // atan2f acosf asinf sqrtf fmodf
constexpr uint32_t kSetDirection = 0x12C96D0, kUpdatePlayer = 0x12C8CA0, kApplyTurnDelta = 0x35ABF60, kTimeOfDay = 0x3D4FDE0;
constexpr uint32_t kTellLevel = 0xCA5E30, kActiveCamera = 0x1734F70; // replaced: need a real level / camera
constexpr uint32_t kSineTable = 0x13962E0C;                          // the game fills it at startup
constexpr uint32_t kUiVtable = 0x10508D20, kDrawTextFn = 0x61F36D0, kDrawImageFn = 0x61F5A70, kDrawNinesliceFn = 0x61F61F0, kScissorFn = 0x61FA150;
constexpr uint32_t kSetupUiDrawing = 0x641DAF0;
constexpr int kActorLevel = 0x200, kPlayerClient = 0xDB0;            // Actor -> Level, LocalPlayer -> ClientInstance
constexpr int kScreenAlive = 0x90, kScreenGui = 0xA0;                // ScreenContext: GuiData pointer with its alive flag
constexpr bool kTextView = true;                                      // drawText takes a string view, else a std::string
// Queued text: size, color, alpha, shadow byte, caret, measure (2 floats), align
constexpr int kTextSize = 0x68, kTextColor = 0x40, kTextAlpha = 0x4C, kTextShadow = 0x60, kTextCaret = 0x50, kTextMeasure = 0x54, kTextAlign = 0x5C;
constexpr uint32_t kRenderMesh = 0x4B4F210;                           // mce::Mesh::_renderMesh, the end of every draw
constexpr uint32_t kMeshValid = 0x4B4EE10, kFrameBuilder = 0x4B4A4A0, kSubmitMesh = 0xBEA340; // called by it, replaced
constexpr uint32_t kIdentityMatrix = 0;                              // 0: the UI's view matrix is a constant in the code
constexpr uint32_t kInverseMatrix = 0xED6760;                             // Matrix inverse(const Matrix&): what the hand pass does with the view
