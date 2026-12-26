// ==========================================================================
// Dedmonwakeen's Raid DPS/TPS Simulator.
// Send questions to natehieter@gmail.com
// ==========================================================================

#include "summon_properties.hpp"

#include "config.hpp"

#include <array>

#include "generated/summon_properties.inc"
#if SC_USE_PTR == 1
#include "generated/summon_properties_ptr.inc"
#endif

util::span<const summon_properties_data_t> summon_properties_data_t::data( bool ptr )
{
  return SC_DBC_GET_DATA( __summon_properties_data, __ptr_summon_properties_data, ptr );
}
