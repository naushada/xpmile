#ifndef DATASTORE_WIRE_HPP
#define DATASTORE_WIRE_HPP

/**
 * @file wire.hpp
 * @brief IDataStore operations as bytes, between WsStore and wsdbagent.
 *
 * A request and a reply are each one BSON document. Version 1.
 */

#include "datastore.hpp"

namespace ds::wire {

constexpr std::int64_t kVersion = 1;

Document encode(const Filter &f);
Filter   decode_filter(const Document &d);
Document encode(const Change &c);
Change   decode_change(const Document &d);

/// Run the request against @p store and return the reply.
std::vector<std::uint8_t> serve(IDataStore &store,
                                const std::vector<std::uint8_t> &request);

} // namespace ds::wire

#endif // DATASTORE_WIRE_HPP
