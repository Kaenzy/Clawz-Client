#pragma once
// Where gdk\tools\enginetest.cpp finds things in 1.26.71.1 (RVA) and in the objects it makes up.
#define TEST_IMPORT_NAMES 0 // the image's import slots hold their names (an exe from disk)
constexpr uint32_t kTestImports[] = {0x10CF7758, 0x10CF7720, 0x10CF7738, 0x10CF78D0, 0x10CF77F0}; // atan2f acosf asinf sqrtf fmodf
constexpr uint32_t kSetDirection = 0x12EE660, kUpdatePlayer = 0x12EDC30, kApplyTurnDelta = 0x35D1420, kTimeOfDay = 0x3D75290;
constexpr uint32_t kTellLevel = 0xCCAD70, kActiveCamera = 0x1759F00; // replaced: need a real level / camera
constexpr uint32_t kSineTable = 0x1398AE0C;                          // the game fills it at startup
constexpr uint32_t kUiVtable = 0x10530F50, kDrawTextFn = 0x6218B80, kDrawImageFn = 0x621AF20, kDrawNinesliceFn = 0x621B6A0, kScissorFn = 0x621F600;
constexpr uint32_t kSetupUiDrawing = 0x6442EA0;
constexpr int kActorLevel = 0x200, kPlayerClient = 0xDB0;            // Actor -> Level, LocalPlayer -> ClientInstance
constexpr int kScreenAlive = 0x90, kScreenGui = 0xA0;                // ScreenContext: GuiData pointer with its alive flag
constexpr bool kTextView = true;                                      // drawText takes a string view, else a std::string
// Queued text: size, color, alpha, shadow byte, caret, measure (2 floats), align
constexpr int kTextSize = 0x68, kTextColor = 0x40, kTextAlpha = 0x4C, kTextShadow = 0x60, kTextCaret = 0x50, kTextMeasure = 0x54, kTextAlign = 0x5C;
constexpr uint32_t kRenderMesh = 0x4B746C0;                           // mce::Mesh::_renderMesh, the end of every draw
constexpr uint32_t kMeshValid = 0x4B742C0, kFrameBuilder = 0x4B6F950, kSubmitMesh = 0xC0F280; // called by it, replaced
constexpr uint32_t kIdentityMatrix = 0;                              // 0: the UI's view matrix is a constant in the code
constexpr uint32_t kInverseMatrix = 0xEFB6D0;                             // Matrix inverse(const Matrix&): what the hand pass does with the view
