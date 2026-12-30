#include <algorithm>
#include <array>
#include <cassert>
#include <vector>

#include "config.hpp"

#include "item_scaling.hpp"

#include "util/generic.hpp"

#include "generated/item_scaling.inc"
#if SC_USE_PTR == 1
#include "generated/item_scaling_ptr.inc"
#endif

namespace
{
std::array<std::vector<unsigned>, 2> curve_point_index;
}

void curve_point_t::init_index( bool ptr )
{
  const auto __data = data( ptr );
  auto& index = curve_point_index[ ptr ];
  index.clear();

  if ( __data.empty() )
    return;

  index.resize( __data.back().curve_id + 2 );

  for ( const auto& point : __data )
    index[ point.curve_id + 1 ]++;

  for ( size_t i = 1; i < index.size(); i++ )
    index[ i ] += index[ i - 1 ];
}

util::span<const curve_point_t> curve_point_t::data( bool ptr )
{
  return SC_DBC_GET_DATA( __curve_point_data, __ptr_curve_point_data, ptr );
}

util::span<const curve_point_t> curve_point_t::find( unsigned id, bool ptr )
{
  const auto& index = curve_point_index[ SC_USE_PTR && ptr ];
  assert( !index.empty() && "curve_point_t::find() called before dbc::init()" );

  if ( index.empty() || id >= index.size() - 1 )
  {
    return {};
  }

  return data( ptr ).subspan( index[ id ], index[ id + 1 ] - index[ id ] );
}

util::span<const item_scaling_config_data_t> item_scaling_config_data_t::data( bool ptr )
{
  return SC_DBC_GET_DATA( __item_scaling_config_data, __ptr_item_scaling_config_data, ptr );
}

util::span<const item_scaling_config_data_t> item_scaling_config_data_t::find( int id, bool ptr )
{
  const auto __data = data( ptr );

  auto r = range::equal_range( __data, id, {}, &item_scaling_config_data_t::id );
  if ( r.first == __data.end() )
  {
    return {};
  }

  return { r.first, r.second };
}

util::span<const item_offset_curve_data_t> item_offset_curve_data_t::data( bool ptr )
{
  return SC_DBC_GET_DATA( __item_offset_curve_data, __ptr_item_offset_curve_data, ptr );
}

util::span<const item_offset_curve_data_t> item_offset_curve_data_t::find( int id, bool ptr )
{
  const auto __data = data( ptr );

  auto r = range::equal_range( __data, id, {}, &item_offset_curve_data_t::id );
  if ( r.first == __data.end() )
  {
    return {};
  }

  return { r.first, r.second };
}

