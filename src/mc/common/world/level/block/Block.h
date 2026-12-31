#pragma once
#include <cstdint>
#include "mc/Util.h"
#include "BlockLegacy.h"

namespace SDK {
    class Block {
    public:
        CLASS_FIELD(BlockLegacy*, legacyBlock, 0x68);
        CLASS_FIELD(uint16_t, data, 0x128); // packed block state bits (Block::mData in 26.70)

        BlockLegacy* getBlockType() const { return hat::member_at<BlockLegacy*>(const_cast<Block*>(this), 0x68); }
        uint16_t getData() const { return hat::member_at<uint16_t>(const_cast<Block*>(this), 0x128); }

        bool getState(uint64_t stateId, int& value) const {
            auto* type = getBlockType();
            return type && type->getState(stateId, getData(), value);
        }

        // VanillaStates::redstone_signal has ID 0x25 in 26.70 and is only
        // present on redstone_wire's BlockType (4 packed bits, 0..15).
        bool getRedstoneSignal(int& value) const {
            constexpr uint64_t RedstoneSignalStateId = 0x25;
            return getState(RedstoneSignalStateId, value);
        }

        virtual ~Block() = 0;
        virtual int getRenderLayer() const = 0;
    };
}
