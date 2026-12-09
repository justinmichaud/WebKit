/*
 * Copyright (C) 2004, 2005, 2006, 2007, 2008, 2013 Apple Inc. All rights reserved.
 * Copyright (C) 2010 Patrick Gansterer <paroga@paroga.com>
 * Copyright (C) 2012 Google Inc. All rights reserved.
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Library General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Library General Public License for more details.
 *
 * You should have received a copy of the GNU Library General Public License
 * along with this library; see the file COPYING.LIB.  If not, write to
 * the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301, USA.
 *
 */

#pragma once

#include <wtf/CompactPtr.h>
#include <wtf/HashSet.h>
#include <wtf/Packed.h>
#include <array>
#include <wtf/text/StringHash.h>
#include <wtf/text/StringHasher.h>
#include <wtf/text/StringImpl.h>

namespace WTF {

class StringImpl;

// There is a single atom string table, shared by all threads. It is only accessed by AtomStringImpl, with its lock held.
// Prototype: it is split into shards by the top bits of each string's hash, each shard with its own lock, so that threads
// atomizing at the same time (a helper thread decoding a bytecode cache file while the main thread runs) rarely wait for
// each other. The bits that pick the shard are not the low bits that pick a bucket within it.
class AtomStringTable {
    WTF_DEPRECATED_MAKE_FAST_ALLOCATED(AtomStringTable);
public:
    // If CompactPtr is 32bit, it is more efficient than PackedPtr (6 bytes).
    // We select underlying implementation based on CompactPtr's efficacy.
    using StringEntry = std::conditional_t<CompactPtrTraits<StringImpl>::is32Bit, CompactPtr<StringImpl>, PackedPtr<StringImpl>>;
    using StringTableImpl = HashSet<StringEntry>;

    static constexpr unsigned shardBits = 6;
    static constexpr unsigned shardCount = 1 << shardBits;
    static constexpr unsigned hashBits = sizeof(unsigned) * 8 - StringHasher::flagCount;
    static unsigned shardIndex(unsigned hash) { return (hash >> (hashBits - shardBits)) & (shardCount - 1); }

    AtomStringTable();

    StringTableImpl& table(unsigned shard) LIFETIME_BOUND { return m_tables[shard]; }

private:
    std::array<StringTableImpl, shardCount> m_tables;
};

}
using WTF::AtomStringTable;
