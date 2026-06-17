#include "lob/node_pool.hpp"

namespace lob {

static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= NodeArena::kGranule,
              "chunks from operator new must be aligned to the block granule");

NodeArena::~NodeArena() {
    for (std::byte* c : chunks_) {
        LOB_UNPOISON(c, kChunkBytes);
        ::operator delete(c);
    }
}

void* NodeArena::refill(Pool& p, std::size_t block) {
    // Reserve the slot first so a failed push_back cannot leak the chunk.
    chunks_.reserve(chunks_.size() + 1);
    auto* chunk = static_cast<std::byte*>(::operator new(kChunkBytes));
    chunks_.push_back(chunk);
    LOB_POISON(chunk, kChunkBytes); // unused blocks stay poisoned until handed out
    p.bump = chunk + block;
    p.end = chunk + kChunkBytes / block * block;
    LOB_UNPOISON(chunk, block);
    return chunk;
}

} // namespace lob
