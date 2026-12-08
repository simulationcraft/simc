// ==========================================================================
// Dedmonwakeen's Raid DPS/TPS Simulator.
// Send questions to natehieter@gmail.com
// ==========================================================================

#ifndef SUMMON_PROPERTIES_HPP
#define SUMMON_PROPERTIES_HPP

#include "client_data.hpp"
#include "util/span.hpp"
#include <cstdint>

struct summon_properties_data_t
{
  unsigned id;
  int control;
  int id_faction;
  int title;
  int slot;
  uint64_t flags;

  static const summon_properties_data_t& find( unsigned id, bool ptr )
  { return dbc::find<summon_properties_data_t>( id, ptr, &summon_properties_data_t::id ); }

  static const summon_properties_data_t& nil()
  { return dbc::nil<summon_properties_data_t>; }

  static util::span<const summon_properties_data_t> data( bool ptr );
};

#endif /* SUMMON_PROPERTIES_HPP */
