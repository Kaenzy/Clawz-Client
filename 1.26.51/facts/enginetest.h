#pragma once
// Where gdk\tools\enginetest.cpp finds things in 1.26.51.1 (RVA) and in the objects it makes up.
#define TEST_IMPORT_NAMES 0x2180 // the image's import slots are empty: the names' table is this far before them
constexpr uint32_t kTestImports[] = {0xF104448, 0xF104410, 0xF104428, 0xF1044F0};
constexpr uint32_t kSetDirection = 0x6733BD0, kUpdatePlayer = 0x6733290, kApplyTurnDelta = 0x47617C0, kTimeOfDay = 0x23122E0;
constexpr uint32_t kTellLevel = 0x25CDC90, kActiveCamera = 0x9ECE50; // replaced: need a real level / camera
constexpr uint32_t kSineTable = 0x11D6973C;                          // the game fills it at startup
constexpr uint32_t kUiVtable = 0xE9958B0, kDrawTextFn = 0x662FF50, kDrawImageFn = 0x66324C0, kDrawNinesliceFn = 0x6632CA0, kScissorFn = 0x6637050;
constexpr uint32_t kSetupUiDrawing = 0x4830490;
constexpr int kActorLevel = 0x1D8, kPlayerClient = 0xD70;            // Actor -> Level, LocalPlayer -> ClientInstance
constexpr int kScreenAlive = 0x98, kScreenGui = 0xA8;                // ScreenContext: GuiData pointer with its alive flag
constexpr bool kTextView = false;                                     // drawText takes a string view, else a std::string
// Queued text: size, color, alpha, shadow byte, caret, measure (2 floats), align
constexpr int kTextSize = 0x60, kTextColor = 0x38, kTextAlpha = 0x44, kTextShadow = 0x48, kTextCaret = 0x4C, kTextMeasure = 0x50, kTextAlign = 0x58;
constexpr uint32_t kRenderMesh = 0x4B04470;                           // mce::Mesh::_renderMesh, the end of every draw
constexpr uint32_t kMeshValid = 0x4B03FF0, kFrameBuilder = 0x4AFC5D0, kSubmitMesh = 0x5E9C650; // called by it, replaced
constexpr uint32_t kIdentityMatrix = 0x11DA973C;                      // filled by the game at startup, the UI's view matrix
constexpr uint32_t kInverseMatrix = 0x538890;                             // Matrix inverse(const Matrix&): what the hand pass does with the view
