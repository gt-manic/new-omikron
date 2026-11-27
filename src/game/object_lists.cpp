#include "game/object_lists.h"

#include "core/orig_addr.h"

namespace omikron::game {

void ObjectLists::recount(int list, int capacity) {
  ORIG_ADDR(0x00409b00);  // RecountObjectList
  List& l = lists_[static_cast<size_t>(list)];
  l.capacity = static_cast<int16_t>(capacity);
  int n = 0;
  while (n < capacity && slot(list, static_cast<size_t>(n)) != -1) ++n;
  l.count = static_cast<int16_t>(n);
}

void ObjectLists::setStock(const std::array<int16_t, 16>& stock) {
  stock_ = stock;
  recount(3, 16);
}

int16_t ObjectLists::slot(int list, size_t index) const {
  if (list == 3) return index < stock_.size() ? stock_[index] : int16_t{-1};
  return state_.objectSlot(list, index);
}

void ObjectLists::write(int list, size_t index, int16_t id) {
  if (list == 3) {
    if (index < stock_.size()) stock_[index] = id;
    return;
  }
  state_.setObjectSlot(list, index, id);
}

int ObjectLists::find(int list, int id) const {
  for (int i = 0; i < count(list); ++i) {
    if (slot(list, static_cast<size_t>(i)) == id) return i;
  }
  return -1;
}

// Ids move down one slot (the last one is lost, but it is empty since the list is not full); the new id goes first.
bool ObjectLists::insert(int list, int id) {
  ORIG_ADDR(0x00409cb0);  // InsertObjectEntry (ids only)
  if (full(list)) return false;
  for (int i = capacity(list) - 1; i > 0; --i) write(list, static_cast<size_t>(i), slot(list, static_cast<size_t>(i) - 1));
  write(list, 0, static_cast<int16_t>(id));
  ++lists_[static_cast<size_t>(list)].count;
  return true;
}

bool ObjectLists::remove(int list, int id) {
  ORIG_ADDR(0x0040a5a0);  // HandleObjectRemoveTag
  const int index = find(list, id);
  if (index < 0) return false;
  removeAt(list, index);
  return true;
}

// Only ids are moved; the 0x38-byte entries are not kept.
void ObjectLists::removeAt(int list, int index) {
  ORIG_ADDR(0x00409dc0);  // RemoveObjectListEntryAt
  for (int i = index; i + 1 < capacity(list); ++i) write(list, static_cast<size_t>(i), slot(list, static_cast<size_t>(i) + 1));
  write(list, static_cast<size_t>(capacity(list)) - 1, -1);
  --lists_[static_cast<size_t>(list)].count;
}

// Deviation: for -1 the original reads the flag in the 0x38-byte entry (byte +0x24) and only removes entries with an empty id;
// we remove the objects with flag 2.
void ObjectLists::removeTagged(int list, int id) {
  ORIG_ADDR(0x0040a6a0);  // RemoveTaggedObjectsByFlag
  if (id != -1) {
    while (remove(list, id)) {
    }
    return;
  }
  for (int i = 0; i < count(list);) {
    const int16_t objectId = slot(list, static_cast<size_t>(i));
    const Header* h = catalog ? catalog(objectId) : nullptr;
    if (h && (h->flags & 2) != 0) {
      remove(list, objectId);
    } else {
      ++i;
    }
  }
}

}  // namespace omikron::game

namespace omikron::game {

// The types read are those of the list's objects (entry +0x22 in the original = the object's `Header::type`).
bool ObjectLists::acceptsInsertion(int list, const Header& object) {
  ORIG_ADDR(0x004098e0);  // RemoveObjectFromList
  const int type = object.type;
  const auto typeOf = [&](int16_t id) -> int {
    const Header* h = catalog ? catalog(id) : nullptr;
    return h ? h->type : -1;
  };
  const auto findType = [&](int wanted) -> int {  // index of the first object of this type, -1 otherwise
    for (int i = 0; i < count(list); ++i) {
      if (typeOf(slot(list, static_cast<size_t>(i))) == wanted) return i;
    }
    return -1;
  };
  const auto apply = [&](const Header& h) {
    if (applyModifiers) applyModifiers(h);
  };
  if (type == 0xC || type == 0xD) {
    apply(object);
    return false;
  }
  if (type < 2 || type > 6) {
    if (type > 6 && type < 0xC && findType(type - 5) >= 0) {  // ammunition whose weapon is carried
      apply(object);
      return false;
    }
    return true;
  }
  if (findType(type) >= 0) {  // weapon already carried
    apply(object);
    return false;
  }
  for (int i = findType(type + 5); i >= 0; i = findType(type + 5)) {  // its carried ammunition leaves the list
    const int16_t id = slot(list, static_cast<size_t>(i));
    if (const Header* h = catalog ? catalog(id) : nullptr) apply(*h);
    remove(list, id);
  }
  return true;
}

}  // namespace omikron::game
