// Copyright (C) 2026 DarkMatter Productions. GPL-3.0-or-later.
#pragma once

#include "src/ui/retained/Runtime.h"

// The scrolling and popup tests load the actual System page. Share its
// display settings, but keep the hosts strict about unknown names and types.
inline bool ReadSystemDisplayCVar( const std::string &name, std::size_t type, openq4::ui::StateValue &value ) {
	if ( type == 0 ) {
		if ( name == "r_volumetricResolution" ) {
			value = 2.;
		} else if ( name == "r_dynamicResolutionMinScale" ) {
			value = 50.;
		} else if ( name == "r_lowLatency" || name == "r_hdrOutput" || name == "r_hdrOutputPeak" ||
					name == "r_hdrOutputPaperWhite" || name == "r_hdrOutputSDRCurve" ||
					name == "r_hdrOutputCalibration" || name == "r_rayTracing" || name == "r_md5Subdivision" ) {
			value = 0.;
		} else {
			return false;
		}
		return true;
	}
	if ( type == 1 ) {
		if ( name == "r_rayTracingAvailable" || name == "r_lowLatencyAvailable" ) {
			value = true;
		} else if ( name == "r_vrr" || name == "r_contactShadows" || name == "r_skinSubsurface" ||
					name == "r_decalLitHighlights" || name == "r_decalSurfaceResponse" ||
					name == "r_rendererFroxelVolumetrics" || name == "r_rendererSSR" ||
					name == "r_rendererSSGI" || name == "r_rendererDynamicResolution" || name == "r_gpuSkinning" ) {
			value = false;
		} else {
			return false;
		}
		return true;
	}
	if ( type == 2 && ( name == "r_rayTracingStatus" || name == "r_lowLatencyStatus" ) ) {
		value = std::string( name == "r_rayTracingStatus" ? "ready" : "reflex" );
		return true;
	}
	return false;
}
