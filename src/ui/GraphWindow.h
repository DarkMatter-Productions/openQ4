// Original support for graphDef widgets used by the Quake 4 SDK debug HUDs.
#ifndef OPENQ4_GRAPHWINDOW_H
#define OPENQ4_GRAPHWINDOW_H

class idGraphWindow : public idWindow {
public:
	idGraphWindow( idDeviceContext *context, idUserInterfaceLocal *owner );

	bool IsDefinitionValid( ) const {
		return definitionValid;
	}

	void PostParse( ) override;
	void Draw( int time, float x, float y ) override;

protected:
	bool ParseInternalVar( const char *name, idParser *source ) override;

private:
	static const int CHANNEL_COUNT = 5;
	static const int AXIS_COUNT	   = 2;
	static const int MAX_HISTORY   = 4096;

	idStr		  watches[ CHANNEL_COUNT ];
	int			  watchRegisters[ CHANNEL_COUNT ];
	idVec4		  colors[ CHANNEL_COUNT ];
	idList<float> samples[ CHANNEL_COUNT ];
	float		  axes[ AXIS_COUNT ] = { };
	idVec4		  axisColors[ AXIS_COUNT ];
	int			  sampleLimit	  = 256;
	int			  written		  = 0;
	int			  cursor		  = 0;
	int			  lastFrame		  = -1;
	int			  lastTime		  = -1;
	float		  scale			  = 1;
	bool		  definitionValid = true;
};

#endif
