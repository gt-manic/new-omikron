#include "game/combination_locks.h"

#include "core/orig_addr.h"

namespace omikron::game {

namespace {

constexpr uint32_t kClsXachen = 0x004e4620, kClsDen = 0x004e4990, kClsGandhar = 0x004e4cb8;
constexpr uint32_t kWXachen = 0x004e44b0, kWDen = 0x004e4970, kWGandhar = 0x004e4c98;
constexpr uint32_t kSelectors[4] = {0x004e4380, 0x004e43c8, 0x004e4410, 0x004e4458};
constexpr uint32_t kDials[4] = {0x004e44d0, 0x004e4518, 0x004e4560, 0x004e45a8};
constexpr uint32_t kDigits[4] = {0x004e47a8, 0x004e47f0, 0x004e4838, 0x004e4880};
enum Fn : uint32_t { kRotateDial = 0x004af9d0, kDenInput = 0x004afbe0, kMoveCursor = 0x004afe90, kPlaceSymbol = 0x004aff90 };
constexpr uint32_t kKeyLeft = 0x1, kKeyRight = 0x2, kKeyUp = 0x4, kKeyDown = 0x8;
constexpr int kSlotClose = 5;

// Xachen: the 14-symbol cycle (0x4e42e8), the combination (0x4e4320) and the start symbols (`DAT_004e450c`, ...).
constexpr int kDialCycle[14] = {7, 0xb, 1, 8, 3, 5, 0xc, 2, 4, 0xa, 0xe, 0xd, 6, 9};
constexpr int kDialTarget[4] = {0xa, 0xe, 7, 9};
constexpr int kDialStart[4] = {1, 2, 3, 4};
// Den: the combination (`INT_004e47e4`, ...).
constexpr int kDenCode[4] = {7, 2, 1, 3};
// Gandhar: the four target cells (row << 16 | column).
constexpr int32_t kCells[4] = {5, 0x10003, 0x40002, 0x50004};
constexpr int kGridMax = 5;
// Xachen: source origin of each symbol in the screen image (0x4e42a8, symbol 0 empty); selector source y 0x17 shows the success marker.
constexpr int16_t kSymbolOrigin[15][2] = {{0, 0},     {488, 0},  {488, 23}, {488, 46}, {488, 69}, {488, 92}, {539, 0},  {539, 23},
                                          {539, 46},  {539, 69}, {539, 92}, {590, 0},  {590, 23},  {590, 46}, {590, 69}};
constexpr int16_t kResultMarkerY = 0x17;
constexpr uint32_t kDenSelectedFlags = 0x40000084;  // selected digit: highlighted
// Gandhar: the four pawns (`PTR_DAT_004e4c80[1..4]`); 6 x 6 grid of 63-point cells, the first at (135, 61).
constexpr uint32_t kPawns[4] = {0x004e4b60, 0x004e4ba8, 0x004e4bf0, 0x004e4c38};
constexpr int16_t kGridX = 0x87, kGridY = 0x3D, kGridStep = 0x3F;
// Den: digit `v` shows the image strip at y = v x 46; the two arrows (`+0x34` = render flags).
constexpr int16_t kDenDigitStep = 0x2E;
constexpr uint32_t kDenArrows[2] = {0x004e48c8, 0x004e4910};

}  // namespace

CombinationLocks::CombinationLocks(ui::System& system, int& scriptStateValue) : system_(system), scriptState_(scriptStateValue) { bindHandlers(); }

void CombinationLocks::bindHandlers() {
  clsXachen_ = system_.classAt(kClsXachen);
  clsDen_ = system_.classAt(kClsDen);
  clsGandhar_ = system_.classAt(kClsGandhar);
  wXachen_ = system_.widgetAt(kWXachen);
  wDen_ = system_.widgetAt(kWDen);
  wGandhar_ = system_.widgetAt(kWGandhar);
  for (int i = 0; i < 4; ++i) {
    selectorElement_[i] = system_.elementAt(kSelectors[i]);
    dialElement_[i] = system_.elementAt(kDials[i]);
    digitElement_[i] = system_.elementAt(kDigits[i]);
    pawnElement_[i] = system_.elementAt(kPawns[i]);
  }
  arrowElement_[0] = system_.elementAt(kDenArrows[0]);
  arrowElement_[1] = system_.elementAt(kDenArrows[1]);
  ui::System& u = system_;
  u.bind(kRotateDial, [this](ui::Instance& i, int e) { return rotateDial(i, e); });
  u.bind(kDenInput, [this](ui::Instance& i, int w) { return denInput(i, w); });
  u.bind(kMoveCursor, [this](ui::Instance& i, int w) { return moveCursor(i, w); });
  u.bind(kPlaceSymbol, [this](ui::Instance& i, int e) { return placeSymbol(i, e); });
}

int CombinationLocks::dial(int index) const { return system_.element(dialElement_[index]).listIndex; }
int CombinationLocks::digit(int index) const { return system_.element(digitElement_[index]).listIndex; }
int CombinationLocks::cursorRow() const {
  const ui::Widget& w = system_.widget(wGandhar_);
  return static_cast<int>(static_cast<uint32_t>(system_.element(w.elements.front()).listIndex) >> 16);
}
int CombinationLocks::cursorColumn() const {
  const ui::Widget& w = system_.widget(wGandhar_);
  return system_.element(w.elements.front()).listIndex & 0xffff;
}

// Xachen: selector 0, dials 1, 2, 3, 4; Den: four digits to 0 but the current digit index is not reset; Gandhar: cursor at
// (0, 0), no pawn, no cell.
void CombinationLocks::initialize(ui::Instance& inst, int screenId) {
  inst.screen = screenId;
  inst.mode = -1;  // the screen table's "default value"
  switch (screenId) {
    case 0x0E:
      ORIG_ADDR(0x004af750);  // InitializeXachenScreen
      system_.widget(wXachen_).index = 0;
      // Success markers hidden at source (0, 0), dials show their start symbols.
      for (int i = 0; i < 4; ++i) {
        ui::Element& selector = system_.element(selectorElement_[i]);
        selector.listIndex = static_cast<int32_t>(kDials[i]);  // selector `+0x3C` = its dial's address
        selector.litX = 0;
        selector.litY = 0;
        system_.setObjectRenderFlags(selectorElement_[i], 0x40000008, false);
        showSymbol(i, kDialStart[i]);
      }
      inst.cls = clsXachen_;
      break;
    case 0x0D:
      ORIG_ADDR(0x004afb10);  // InitializeDenScreen
      system_.cls(clsDen_).current = 0;
      system_.setObjectRenderFlags(system_.selectedElement(wDen_), kDenSelectedFlags, true);
      system_.setObjectRenderFlags(arrowElement_[0], 0x20000002, true);
      system_.setObjectRenderFlags(arrowElement_[1], 0x20000002, true);
      for (int i = 0; i < 4; ++i) {  // digits to 0, red (`+8` = 0xFF, `+9` = 0; blue unchanged)
        ui::Element& digit = system_.element(digitElement_[i]);
        digit.listIndex = 0;
        digit.dimY = 0;
        digit.colorR = 0xFF;
        digit.colorG = 0;
      }
      inst.cls = clsDen_;
      break;
    default:  // 0x0C
      ORIG_ADDR(0x004afdf0);  // InitializeGandharDoorScreen
      system_.cls(clsGandhar_).current = 0;
      system_.widget(wGandhar_).index = 0;
      system_.element(system_.selectedElement(wGandhar_)).listIndex = 0;
      for (int i = 0; i < 4; ++i) system_.setObjectRenderFlags(pawnElement_[i], 0x40000001, true);  // pawns hidden
      placed_ = 0;
      occupied_ = 0;
      inst.cls = clsGandhar_;
      break;
  }
  system_.activate(inst);
}

// The activated selector's dial is the one of the same rank; its symbol moves to the next in the cycle (a symbol outside the
// cycle gives the first). All four on the combination: value 1, close in 4000 ms.
int CombinationLocks::rotateDial(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x004af9d0);  // RotateCombinationDial
  int k = 0;
  while (k < 3 && selectorElement_[k] != elementIndex) ++k;
  ui::Element& dial = system_.element(dialElement_[k]);
  int position = -1;
  for (int i = 0; i < 14; ++i) {
    if (kDialCycle[i] == dial.listIndex) {
      position = i;
      break;
    }
  }
  ++position;
  if (position > 13) position = 0;
  const int symbol = kDialCycle[position];
  if (symbol > 0 && symbol < 0xf) showSymbol(k, symbol);
  for (int i = 0; i < 4; ++i) {
    if (system_.element(dialElement_[i]).listIndex != kDialTarget[i]) return 0;
  }
  showResultMarkers();
  system_.playSound(0x2B);  // `PlaySoundByIndex(0x2b)`: xach003
  scriptState_ = 1;
  system_.invokeTimer(kSlotClose, 4000, inst);
  return 0;
}

// `SetDialSymbol` (0x4af9a0, inlined by its callers): `+0x3C` = symbol number, `+0xC` / `+0xE` = its source origin in the image.
void CombinationLocks::showSymbol(int dial, int symbol) {
  ui::Element& e = system_.element(dialElement_[dial]);
  e.litX = kSymbolOrigin[symbol][0];
  e.litY = kSymbolOrigin[symbol][1];
  e.listIndex = symbol;
}

// Dead code in `Runtime.exe` (no references): `RotateCombinationDial` inlines the same sequence. The four markers take source y
// 0x17 and are shown.
void CombinationLocks::showResultMarkers() {
  ORIG_ADDR(0x004af900);  // ShowCombinationResultMarkers
  for (int i = 0; i < 4; ++i) {
    ui::Element& selector = system_.element(selectorElement_[i]);
    selector.litX = 0;
    selector.litY = kResultMarkerY;
    system_.setObjectRenderFlags(selectorElement_[i], 0x40000008, true);
  }
}

// Key priority: up (digit - 1, 0 -> 9), down (digit + 1, 9 -> 0), left (previous digit, stops at 0), right (next, stops at 3).
// The digit is written only when up or down is held. The combination is checked on every call.
int CombinationLocks::denInput(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x004afbe0);  // HandleDenCodeInput
  ui::Widget& w = system_.widget(widgetIndex);
  const uint32_t keys = inst.keys;
  int value = system_.element(w.elements[static_cast<size_t>(w.index)]).listIndex;
  if ((keys & kKeyUp) != 0) {
    value = value == 0 ? 9 : value - 1;
  } else if ((keys & kKeyDown) != 0) {
    value = value < 9 ? value + 1 : 0;
  } else if ((keys & kKeyLeft) != 0) {
    if (w.index != 0) {
      system_.setObjectRenderFlags(system_.selectedElement(widgetIndex), kDenSelectedFlags, false);  // highlight moves to the new digit
      --w.index;
      system_.setObjectRenderFlags(system_.selectedElement(widgetIndex), kDenSelectedFlags, true);
    }
  } else if ((keys & kKeyRight) != 0) {
    if (w.index < 3) {
      system_.setObjectRenderFlags(system_.selectedElement(widgetIndex), kDenSelectedFlags, false);
      ++w.index;
      system_.setObjectRenderFlags(system_.selectedElement(widgetIndex), kDenSelectedFlags, true);
    }
  }
  if ((keys & (kKeyUp | kKeyDown)) != 0) {
    ui::Element& digit = system_.element(w.elements[static_cast<size_t>(w.index)]);
    digit.listIndex = value;
    digit.dimY = static_cast<int16_t>(value * kDenDigitStep);
  }
  for (int i = 0; i < 4; ++i) {
    if (system_.element(digitElement_[i]).listIndex != kDenCode[i]) return 0;
  }
  for (int i = 0; i < 4; ++i) {  // solved: digits turn green and freeze (flag 4 = disabled, 0x80 removed), arrows lose their flags
    ui::Element& digit = system_.element(digitElement_[i]);
    digit.colorR = 0;
    digit.colorG = 0xFF;
    system_.setObjectRenderFlags(digitElement_[i], 0x40000004, true);
    system_.setObjectRenderFlags(digitElement_[i], 0x40000080, false);
  }
  system_.element(arrowElement_[0]).f34 = 0;
  system_.element(arrowElement_[1]).f34 = 0;
  system_.playSound(0x22);  // `PlaySoundByIndex(0x22)`: den004
  scriptState_ = 1;
  system_.invokeTimer(kSlotClose, 2000, inst);
  return 0;
}

// The cursor (`+0x3C` = row << 16 | column) moves one cell on the 6 x 6 grid, no wrap; priority up, down, left, right. If it
// did not move, validation is handled.
int CombinationLocks::moveCursor(ui::Instance& inst, int widgetIndex) {
  ORIG_ADDR(0x004afe90);  // MoveCombinationCursor
  ui::Element& cursor = system_.element(system_.selectedElement(widgetIndex));
  const int oldColumn = cursor.listIndex & 0xffff;
  const int oldRow = static_cast<int>(static_cast<uint32_t>(cursor.listIndex) >> 16);
  int column = oldColumn, row = oldRow;
  const uint32_t keys = inst.keys;
  if ((keys & kKeyUp) != 0) {
    if (row != 0) --row;
  } else if ((keys & kKeyDown) != 0) {
    if (row < kGridMax) ++row;
  } else if ((keys & kKeyLeft) != 0) {
    if (column != 0) --column;
  } else if ((keys & kKeyRight) != 0) {
    if (column < kGridMax) ++column;
  }
  cursor.x = cursor.dimX = static_cast<int16_t>(column * kGridStep + kGridX);  // grid origin + 63 points per cell
  cursor.y = cursor.dimY = static_cast<int16_t>(row * kGridStep + kGridY);
  cursor.listIndex = static_cast<int32_t>((static_cast<uint32_t>(row) << 16) | static_cast<uint32_t>(column));
  if (column == oldColumn && row == oldRow) return system_.handleMenuElementActivation(inst, widgetIndex);
  return 1;
}

// One more pawn on the cursor cell; a target cell sets its bit; the fourth pawn closes in 1500 ms; all four bits: value 1 and
// close in 4000 ms.
int CombinationLocks::placeSymbol(ui::Instance& inst, int elementIndex) {
  ORIG_ADDR(0x004aff90);  // PlaceCombinationSymbol
  ++placed_;
  const int32_t cell = system_.element(elementIndex).listIndex;
  if (placed_ >= 1 && placed_ <= 4) {  // the original writes through `PTR_DAT_004e4c80[pawns]`: a fifth pawn would find 0 there, timer 5 prevents it
    ui::Element& pawn = system_.element(pawnElement_[placed_ - 1]);
    pawn.x = pawn.dimX = static_cast<int16_t>((cell & 0xFFFF) * kGridStep + kGridX);
    pawn.y = pawn.dimY = static_cast<int16_t>((static_cast<uint32_t>(cell) >> 16) * kGridStep + kGridY);
    system_.setObjectRenderFlags(pawnElement_[placed_ - 1], 0x40000001, false);
  }
  for (int i = 0; i < 4; ++i) {
    if (cell == kCells[i]) occupied_ |= 1 << i;
  }
  if (placed_ == 4) {
    system_.invokeTimer(kSlotClose, 0x5dc, inst);
    system_.playSound(0x26);  // `PlaySoundByIndex(0x26)`: gan004
  }
  if (occupied_ == 0xf) {
    scriptState_ = 1;
    system_.invokeTimer(kSlotClose, 4000, inst);
    system_.playSound(0x27);  // `PlaySoundByIndex(0x27)`: gan005
  }
  return 0;
}

}  // namespace omikron::game
