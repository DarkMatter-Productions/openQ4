#include "DeviceContext.h"
#include "Window.h"
#include "UserInterfaceLocal.h"
#include "GraphWindow.h"

#include <float.h>

idGraphWindow::idGraphWindow( idDeviceContext *context, idUserInterfaceLocal *owner ) : idWindow( context, owner ) {
	for ( int i = 0; i < CHANNEL_COUNT; ++i ) {
		colors[ i ].Set( 1, 1, 1, 1 );
		watchRegisters[ i ] = -1;
	}
	for ( int i = 0; i < AXIS_COUNT; ++i ) {
		axisColors[ i ].Zero( );
	}
}

bool idGraphWindow::ParseInternalVar( const char *name, idParser *source ) {
	for ( int i = 0; i < CHANNEL_COUNT; ++i ) {
		if ( idStr::Icmp( name, va( "watch%d", i + 1 ) ) == 0 ) {
			idToken token;
			if ( !source->ReadToken( &token ) ) {
				definitionValid = false;
				source->Error( "graphDef watch requires a GUI state key or expression" );
				return true;
			}
			watchRegisters[ i ] = -1;
			watches[ i ].Clear( );
			if ( token == "(" ) {
				watchRegisters[ i ] = static_cast<int>( ParseExpression( source ) );
				if ( !source->CheckTokenString( ")" ) ) {
					definitionValid = false;
					source->Error( "graphDef watch expression requires a closing parenthesis" );
				}
				return true;
			}
			if ( token.type != TT_STRING && token.type != TT_NAME ) {
				definitionValid = false;
				source->Error( "graphDef watch requires a GUI state key or expression" );
				if ( token == "}" ) {
					source->UnreadToken( &token );
				}
				return true;
			}
			watches[ i ] = token;
			if ( watches[ i ].Icmpn( "gui::", 5 ) == 0 ) {
				watches[ i ] = watches[ i ].Mid( 5, watches[ i ].Length( ) - 5 );
			}
			return true;
		}
		if ( idStr::Icmp( name, va( "watchcolor%d", i + 1 ) ) == 0 ) {
			ParseVec4( source, colors[ i ] );
			return true;
		}
	}
	for ( int i = 0; i < AXIS_COUNT; ++i ) {
		if ( idStr::Icmp( name, va( "axis%d", i + 1 ) ) == 0 ) {
			axes[ i ] = source->ParseFloat( );
			return true;
		}
		if ( idStr::Icmp( name, va( "axisColor%d", i + 1 ) ) == 0 ) {
			ParseVec4( source, axisColors[ i ] );
			return true;
		}
	}
	if ( idStr::Icmp( name, "statSize" ) == 0 ) {
		sampleLimit = source->ParseInt( );
		if ( sampleLimit < 2 || sampleLimit > MAX_HISTORY ) {
			definitionValid = false;
			source->Error( "graphDef statSize must be between 2 and %d", MAX_HISTORY );
		}
		return true;
	}
	if ( idStr::Icmp( name, "scale" ) == 0 ) {
		scale = source->ParseFloat( );
		if ( !( scale > 0 && scale <= FLT_MAX ) ) {
			definitionValid = false;
			source->Error( "graphDef scale must be positive and finite" );
			scale = 1;
		}
		return true;
	}
	return idWindow::ParseInternalVar( name, source );
}

void idGraphWindow::PostParse( ) {
	idWindow::PostParse( );
	if ( !definitionValid ) {
		return;
	}
	for ( int i = 0; i < CHANNEL_COUNT; ++i ) {
		samples[ i ].SetNum( watches[ i ].IsEmpty( ) && watchRegisters[ i ] < 0 ? 0 : sampleLimit );
	}
	written	  = 0;
	cursor	  = 0;
	lastFrame = -1;
	lastTime  = -1;
}

void idGraphWindow::Draw( int time, float x, float y ) {
	const idDict &state = gui->State( );
	const int	  frame = state.GetInt( "debugHudFrame", "-1" );
	if ( frame >= 0 ? frame != lastFrame : time != lastTime ) {
		for ( int channel = 0; channel < CHANNEL_COUNT; ++channel ) {
			if ( samples[ channel ].Num( ) == sampleLimit ) {
				const float value = watchRegisters[ channel ] >= 0 ? EvalRegs( watchRegisters[ channel ], true )
																   : state.GetFloat( watches[ channel ] );
				samples[ channel ][ cursor ] = value >= 0 && value <= FLT_MAX ? value : 0;
			}
		}
		cursor	  = ( cursor + 1 ) % sampleLimit;
		written	  = Min( written + 1, sampleLimit );
		lastFrame = frame;
		lastTime  = time;
	}
	const float width  = clientRect.w;
	const float height = clientRect.h;
	if ( !( width > 0 && height > 0 ) ) {
		return;
	}
	const float dx		  = width / sampleLimit;
	int			populated = 0;
	for ( int channel = 0; channel < CHANNEL_COUNT; ++channel ) {
		if ( samples[ channel ].Num( ) != 0 ) {
			++populated;
		}
	}
	for ( int channel = 0; channel < CHANNEL_COUNT; ++channel ) {
		if ( samples[ channel ].Num( ) == 0 ) {
			continue;
		}
		float previous = 0;
		for ( int i = 0; i < written; ++i ) {
			const int	index  = ( cursor - written + i + sampleLimit ) % sampleLimit;
			const float value  = idMath::ClampFloat( 0, height, samples[ channel ][ index ] * scale );
			const float top	   = populated == 1 ? value : Max( previous, value );
			const float bottom = populated == 1 ? 0 : Min( previous, value );
			dc->DrawFilledRect( clientRect.x + ( sampleLimit - written + i ) * dx, clientRect.y + height - top, dx,
								Max( 0.5f, top - bottom ), colors[ channel ] );
			previous = value;
		}
	}
	for ( int i = 0; i < AXIS_COUNT; ++i ) {
		const float h = axes[ i ] * scale;
		if ( axisColors[ i ].w > 0 && h >= 0 && h <= height ) {
			dc->DrawFilledRect( clientRect.x, clientRect.y + height - h, width, 0.5f, axisColors[ i ] );
		}
	}
}
