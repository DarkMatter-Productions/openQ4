// Startup cinematics. SPDX-License-Identifier: GPL-3.0-or-later
#include "Session_local.h"

#ifdef ID_DEDICATED
void idSessionLocal::DrawStartupLogo() {}
void idSessionLocal::StopStartupLogo() {}
#else

#include "StartupLogo.h"
#include "../sound/snd_local.h"
#include <csetjmp>

extern "C" {
#include "../external/jpeg-6/jpeglib.h"
}

static idCVar com_originalPublisherLogo( "com_originalPublisherLogo", "0", CVAR_SYSTEM | CVAR_BOOL | CVAR_ARCHIVE,
	"play the original Activision movie in place of Bethesda when its remaster is installed" );

namespace {
using Movie = openq4::StartupMovie;
using Remaster = openq4::StartupLogo;
const char *const imageName = "_startupMovie";
const int musicChannel = 2;

// A retail logo material loops and has no end notification. Bound its one
// pass by the number of 30 Hz pictures in the original RoQ.
struct Logo {
	Remaster::Clip clip;
	const char *stem;
	const char *shader;
	int frames;
	int playbackFrames;
	float aspect;
	const char *next;
};
const Logo playlist[] = {
	{ Remaster::Id, "idlogo", "cine_id_logo", 376, 376, 4.f/3, "IntroStartRavenLogo" },
	{ Remaster::Raven, "raven_logo", "cine_raven_logo", 505, 568, 4.f/3, "IntroStartBethsoftLogo" },
	{ Remaster::Bethesda, "bethsoft_logo", "cine_bethsoft_logo", 150, 152, 16.f/9, "IntroFinishVideos" }
};

bool CreateMovieImage( int width, int height ) {
	idImageOpts options;
	options.width = width;
	options.height = height;
	options.format = FMT_RGBA8;
	options.numLevels = 1;
	options.isPersistant = true;
	return renderSystem->CreateImage( imageName, &options, TF_LINEAR ) != nullptr;
}

struct JpegError {
	jpeg_error_mgr base;
	std::jmp_buf *jump;
};

void FailFrame( j_common_ptr info ) {
	std::longjmp( *reinterpret_cast<JpegError *>( info->err )->jump, 1 );
}

// jpeg-6 is built for four-byte pixels. A corrupt optional movie must never
// reach its default fatal error handler or resize the output allocation.
bool DecodeFrame( jpeg_decompress_struct &info, byte *data, int size, byte *pixels ) {
	JpegError error;
	std::jmp_buf jump;
	error.jump = &jump;
	info.err = jpeg_std_error( &error.base );
	error.base.error_exit = FailFrame;
	if ( setjmp( jump ) ) {
		jpeg_destroy_decompress( &info );
		return false;
	}
	jpeg_create_decompress( &info );
	jpeg_stdio_src( &info, data, size );
	if ( jpeg_read_header( &info, TRUE ) != JPEG_HEADER_OK || info.image_width != Movie::Width ||
			info.image_height != Movie::Height || info.num_components != 3 || info.progressive_mode ) {
		jpeg_destroy_decompress( &info );
		return false;
	}
	info.out_color_space = JCS_RGB;
	if ( !jpeg_start_decompress( &info ) || info.output_components != 4 ) {
		jpeg_destroy_decompress( &info );
		return false;
	}
	while ( info.output_scanline < info.output_height ) {
		JSAMPROW row = pixels + info.output_scanline * Movie::Width * 4;
		if ( jpeg_read_scanlines( &info, &row, 1 ) != 1 ) {
			jpeg_destroy_decompress( &info );
			return false;
		}
		for ( int x = 3; x < Movie::Width * 4; x += 4 ) row[x] = 255;
	}
	const bool ok = jpeg_finish_decompress( &info ) && error.base.num_warnings == 0;
	jpeg_destroy_decompress( &info );
	return ok;
}
} // namespace

struct startupLogo_t {
	int number;
	int start = 0;
	int lastFrame = -1;
	int restart = -1;
	idFileLocal file;
	Movie movie;
	std::vector<byte> jpeg, pixels;
	const idMaterial *material = nullptr;
	idCinematic *roq = nullptr; // owned by the retail material
	Remaster remaster;
	bool haveWide = false;
	int frameCount = 0;

	startupLogo_t( int number, const char *path ) : number( number ), file( fileSystem->OpenFileRead( path ) ) {}

	bool Read( int pos, void *dest, int bytes ) {
		return file->Seek( pos, FS_SEEK_SET ) == 0 && file->Read( dest, bytes ) == bytes;
	}

	bool DecodeAVI( int frame ) {
		const auto chunk = movie.video[frame];
		jpeg.resize( chunk.size );
		if ( !Read( chunk.offset, jpeg.data(), chunk.size ) ) return false;
		pixels.resize( Movie::Width * Movie::Height * 4 );
		jpeg_decompress_struct info = {};
		return DecodeFrame( info, jpeg.data(), chunk.size, pixels.data() );
	}

	cinData_t RetailFrame( int frame ) {
		// ImageForTime counts decoded pictures from one. Round up so the
		// decoder stops on exactly the requested frame at 30 Hz.
		return roq->ImageForTime( ( ( frame + 1 ) * 1000 + Movie::FPS - 1 ) / Movie::FPS );
	}

	bool DecodeRetail( int frame ) {
		const Logo &entry = playlist[number - 1];
		// Even if a slow frame crossed the wide shot, save it before the
		// forward-only decoder advances to the close-up.
		if ( entry.clip == Remaster::Id && !haveWide && frame >= Remaster::WideFrame ) {
			const cinData_t wide = RetailFrame( Remaster::WideFrame );
			if ( !wide.image || wide.imageWidth != Remaster::Size || wide.imageHeight != Remaster::Size ) return false;
			remaster.KeepWideFrame( wide.image );
			haveWide = true;
		}
		const cinData_t data = RetailFrame( frame );
		return remaster.Render( entry.clip, frame, data.image, data.imageWidth, data.imageHeight, pixels );
	}

	bool Upload( int frame ) {
		const int current = renderSystem->GetVideoRestartCount();
		if ( lastFrame == frame && restart == current ) return true;
		if ( lastFrame != frame ) {
			const bool decoded = roq ? DecodeRetail( frame ) : DecodeAVI( frame );
			if ( !decoded ) return false;
		}
		if ( current != restart ) {
			if ( !CreateMovieImage( Movie::Width, Movie::Height ) ) return false;
			restart = current;
		}
		if ( !renderSystem->UploadImage( imageName, pixels.data(), Movie::Width, Movie::Height ) ) return false;
		lastFrame = frame;
		return true;
	}

	void Begin( const Logo &entry, const char *path, idSoundWorld *world ) {
		// Precache just the chosen clip. A skipped intro loads no media.
		struct LoadScope {
			const bool previous = declManager->GetInsideLoad();
			LoadScope() { declManager->SetInsideLoad( true ); }
			~LoadScope() { declManager->SetInsideLoad( previous ); }
		} load;
		const char *sound = entry.shader;
		if ( file ) {
			if ( movie.Parse( file->Length(), [this]( int pos, void *dest, int size ) { return Read( pos, dest, size ); } ) && Upload( 0 ) ) {
				material = declManager->FindMaterial( "_retained/_startupMovie" );
				frameCount = int( movie.video.size() );
				sound = path;
			} else {
				common->Warning( "Invalid startup movie %s, using the retail logo", path );
			}
		}
		if ( !material ) {
			material = declManager->FindMaterial( va( "video/%s", entry.stem ), false );
			if ( !material || material->CinematicLength() <= 0 ) {
				material = nullptr;
				return;
			}
			frameCount = entry.frames;
			material->ResetCinematicTime( 0 );
			roq = material->GetStage( 0 )->texture.cinematic;
			if ( roq && Upload( 0 ) ) {
				material = declManager->FindMaterial( "_retained/_startupMovie" );
				frameCount = entry.playbackFrames;
			} else {
				// A mod may have replaced the movie with a different size.
				roq = nullptr;
				material->ResetCinematicTime( eventLoop->Milliseconds() );
			}
		}
		// Resolve the soundtrack before starting either clock. The normal
		// menu channel owns volume, mute, device recovery and interruption.
		declManager->FindSound( sound );
		start = soundSystemLocal.RefreshSoundTime();
		const int duration = world->PlayShaderDirectly( sound, musicChannel );
		common->Printf( "Startup logo: %s (%d frames, audio %d ms)%s\n", lastFrame >= 0 && !roq ? path : entry.stem,
			frameCount, duration, roq ? " remastered from retail at 1920x1080" : "" );
	}
};

void idSessionLocal::StopStartupLogo() {
	if ( !startupLogo ) return;
	menuSoundWorld->PlayShaderDirectly( "", musicChannel );
	// The menu material survives level loads. Release its full-size texture.
	if ( startupLogo->restart >= 0 && renderSystem && CreateMovieImage( 1, 1 ) ) {
		static const byte black[4] = { 0, 0, 0, 255 };
		renderSystem->UploadImage( imageName, black, 1, 1 );
	}
	delete startupLogo;
	startupLogo = nullptr;
}

void idSessionLocal::DrawStartupLogo() {
	idStr value;
	guiMainMenu->GetPresentationValue( "desktop::video_num", value );
	const int number = atoi( value.c_str() );
	if ( number < 1 || number > int( sizeof( playlist ) / sizeof( playlist[0] ) ) ) {
		StopStartupLogo();
		guiMainMenu->HandleNamedEvent( "IntroFinishVideos" );
		return;
	}
	const Logo &entry = playlist[number - 1];
	if ( !startupLogo || startupLogo->number != number ) {
		StopStartupLogo();
		const char *stem = number == 3 && com_originalPublisherLogo.GetBool() ? "atvi_logo" : entry.stem;
		const idStr path = va( "video/remastered/%s.avi", stem );
		startupLogo = new startupLogo_t( number, path );
		startupLogo->Begin( entry, path, menuSoundWorld );
	}

	const bool viewport = renderSystem->GetUseUIViewportFor2D();
	renderSystem->SetUseUIViewportFor2D( false );
	renderSystem->SetColor( colorBlack );
	renderSystem->DrawStretchPic( 0, 0, 640, 480, 0, 0, 1, 1, whiteMaterial );
	renderSystem->SetColor( colorWhite );

	// Pick the frame at the sound clock, including after a stall. With audio
	// off the same clock still advances. Only upload the visible picture.
	const bool hd = startupLogo->lastFrame >= 0;
	const int elapsed = Max( 0, soundSystemLocal.RefreshSoundTime() - startupLogo->start );
	const int frame = int( int64( elapsed ) * Movie::FPS / 1000 );
	const int count = startupLogo->frameCount;
	// The last RoQ packet can loop to the first picture. Hold the previous
	// one through the remaining sound instead, fading out Raven's wordmark.
	const int picture = startupLogo->roq ? Min( frame, entry.frames - 2 ) : frame;
	if ( startupLogo->material && frame < count && ( !hd || startupLogo->Upload( picture ) ) ) {
		if ( startupLogo->roq && entry.clip == Remaster::Raven && frame >= entry.frames ) {
			const float fade = 1 - Remaster::Ease( frame, entry.frames, count - 4 );
			renderSystem->SetColor4( fade, fade, fade, 1 );
		}
		const float aspect = hd ? 16.f/9 : entry.aspect;
		const float screen = float( renderSystem->GetScreenWidth() ) / Max( 1, renderSystem->GetScreenHeight() );
		const float w = 640 * Min( 1.f, aspect / screen );
		const float h = 480 * Min( 1.f, screen / aspect );
		renderSystem->DrawStretchPic( ( 640 - w ) / 2, ( 480 - h ) / 2, w, h, 0, 0, 1, 1, startupLogo->material );
		renderSystem->SetColor( colorWhite );
	} else {
		if ( frame < count ) common->Warning( "Unable to play %s frame %d", entry.stem, frame );
		StopStartupLogo();
		guiMainMenu->HandleNamedEvent( entry.next );
	}
	renderSystem->SetUseUIViewportFor2D( viewport );
}
#endif
