#pragma once
#include <cstdint>
#include "mc/deps/core/StringUtils.h"
#include "mc/Util.h"

namespace SDK {
    // Element of BlockType::mStates (std::map<uint64_t, BlockStateInstance>).
    struct BlockStateInstance {
        uint32_t variationCount; // 0x00
        uint32_t numBits;        // 0x04
        uint32_t endBit;         // 0x08
        uint32_t mask;           // 0x0C
        void* state;             // 0x10

        template<typename T = int>
        T get(uint16_t data) const {
            if (numBits == 0 || numBits > 16) return static_cast<T>(0);
            uint32_t const bits = (0xFFFFu >> (16 - numBits));
            uint32_t const value = bits & (static_cast<uint32_t>(data) >> (endBit - numBits + 1));
            return static_cast<T>(value);
        }
    };

    // MSVC std::map node layout used by BlockType::mStates in 26.70.
    struct BlockStateMapNode {
        BlockStateMapNode* left;   // 0x00
        BlockStateMapNode* parent; // 0x08
        BlockStateMapNode* right;  // 0x10
        bool color;                // 0x18
        bool isNil;                // 0x19
        uint8_t padding[6];        // 0x1A
        uint64_t key;              // 0x20
        BlockStateInstance value;  // 0x28
    };

    struct BlockStateMap {
        BlockStateMapNode* head; // 0x00
        uint64_t size;           // 0x08
    };

    class BlockLegacy {
    public:
        CLASS_FIELD(std::string, translateName, 0x8);  // tile.deepslate_diamond_ore
        CLASS_FIELD(HashedString, name, 0x90);         // deepslate_diamond_ore
        CLASS_FIELD(std::string, Namespace, 0xC8);     // minecraft
        CLASS_FIELD(HashedString, namespacedId, 0xE8); // minecraft:deepslate_diamond_ore

        // BlockType::mStates is at 0x1D8 in 26.70. Returns false when the
        // block type does not define the state or it lives in an altered
        // state collection (redstone_wire's states are in mStates).
        bool getState(uint64_t stateId, uint16_t data, int& value) const {
            auto const* map =
                reinterpret_cast<BlockStateMap const*>(reinterpret_cast<uint8_t const*>(this) + 0x1D8);
            BlockStateMapNode* const head = map->head;
            if (!head) return false;

            BlockStateMapNode* node = head->parent;
            BlockStateMapNode* found = head;
            while (node && !node->isNil) {
                if (node->key >= stateId) {
                    found = node;
                    node = node->left;
                } else {
                    node = node->right;
                }
            }

            if (found == head || found->isNil || found->key != stateId) return false;
            value = found->value.get<int>(data);
            return true;
        }

    private:
        virtual ~BlockLegacy() = 0;
    };
}
