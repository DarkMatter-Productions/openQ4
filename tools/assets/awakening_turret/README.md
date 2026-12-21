# Awakening chaingun turret skin

Rebuilds openQ4's skin for The Awakening's mannable Strogg chaingun turret
(model `common_turret_strogg`, entity `vehicle_q4x_turret_chaingun`, used in
m01 and m04). The expansion's alpha shipped this model with grey
ambient-occlusion bakes as its diffuse maps, a black specular map and a dotted
placeholder in its drum, so it rendered as bare clay.

The runtime files live in `content/baseoq4/pak3`.

| File | What it is |
|---|---|
| `materials/00_awakening_turret_openq4.mtr` | Four skin materials and the finish for the new muzzle assembly |
| `models/openq4/awakening/turret_strogg/turret_strogg0N_{d,s,h,glow}` | Colour, specular, height and glow maps |
| `models/openq4/awakening/turret_strogg/{socket,rotor}.lwo` | Fixed bearing housing and rotating barrel assembly |
| `models/openq4/awakening/turret_strogg/rotary_{d,s}.jpg` | Shared metal and enamel finishes for both pieces |
| `sound/openq4_awakening_turret.sndshd` and `sound/openq4/awakening/turret/*.wav` | Clutch, gearbox loop, ratchet and brake |
| `effects/openq4_awakening_turret_*.fx` | Muzzle flash, tracer and barrel smoke |
| `def/vehicles/awakening_turret_openq4.def` | The turret weapon's `_q4x_openq4` definition and its tracer hitscan and casing defs |

The materials take their tangent-space normals from the player's copy of
The Awakening. The gun, drum and mount add openQ4's own relief at load time
with `addnormals` and `heightmap`. The height masters are 8-bit greyscale
TGAs at the normal maps' native sizes (1024, 512 and 512 respectively).
The rounds use the expansion's normal map directly. No expansion files ship.

## Reading the model

- **Gun and shield (01).** The shield unwrap runs from the front centre,
  around one folded wing, to the back centre. Both wings share it. The
  insignia spans that mirror join, four keepers straddle the seam and the
  three pressed flutes repeat the gun's lower ribs. The sight glows inside
  the circular boss. The feed vents sit in the pocket under the bridge.
- **Drum (02) and ammunition (04).** The gunner looks across the second
  rim strip. The bands and brass dogs follow the rails on both strips.
  Both passes on the covers use the same window cut-outs. The painter
  matches the signed slopes of one intact case rim against the disc to
  locate all 224 heads, including incomplete circles at the perimeter.
- **Mount (03).** Band placement follows the column's height in the bind
  pose. The deck tread stops before the rim and fasteners. The two banks
  of eight vents follow the rake and spacing of the slots in the casting.
- **Rotary assembly.** The existing hexagonal tube fits inside the spindle
  sleeve. Both pieces follow the muzzle joint with the same small offset to
  the centre of the tube. Only the six-barrel cage rolls. The ochre clamp
  marks one barrel so it can be followed through a full turn. The motor
  winds up in 320 ms. A player can fire from 90% of the way through that
  ramp. Trigger release, overheat and dismount let it run down in up to
  1.12 s. Scripted shots keep their original timing.

## Motor sounds

Six original ElevenLabs Sound Effects v2 takes supply the steel impacts,
gearbox, bearing and ratchet. `motor.py` layers and trims them to four
44.1 kHz mono PCM files. The loop spans three revolutions at full speed.
Its pitch and level follow the rotor. The descending ratchet and final
brake share a separate channel so a quick restart can fade the ratchet
while the motor keeps turning. Restoring a save starts the rotor at rest.

The shipped WAV files are ready to use. `python tools/assets/awakening_turret/motor.py`
masters cached takes under `.tmp/turret-art/drive` into its `mix` folder.
Use `--generate` to request missing takes with the project's ElevenLabs
API client. This spends credits and new performances will vary. Audition
them before running with `--export` to replace the four game samples.
The skin builder and normal game builds never call the audio service.

## Rebuilding

Needs Blender 4.x (Cycles) and Python with numpy, scipy, OpenCV and Pillow.

```bash
python tools/assets/awakening_turret/build_skin.py --awakening "<path>/q4xbase" --preview --export
```

1. `blender_bake.py` imports the md5mesh in its bind pose (`blender_md5.py`)
   and bakes, per material, UV coverage, ambient occlusion and object-space
   normals (both through the expansion's normal map, green flipped: id's
   tangent space has texture t growing downward) and object-space position.
2. `paint.py` assigns finishes by mesh island. `details.py` locates the
   receiver panels, hoses, wires and fittings using the normal map's creases
   and integrated height. `relief.py` defines the additional tooling in
   master texels. It uses the same masks for the finish, bevels and exposed
   edges. The painter adds grime, edge wear, stencils, oxidation and muzzle
   heat tint. Only the drum windows' outline comes from the alpha channel
   of the expansion's placeholder colour map.
3. `--preview` renders a Cycles turnaround to `.tmp/awakening_turret/preview`.
4. `--export` copies the masters into `content/baseoq4/pak3` and builds the
   rotary assembly. Run `python tools/assets/awakening_turret/rotary.py`
   to regenerate just the two LightWave models and their maps. Rebuild and
   stage the client with the pack so its expected checksum matches.

For paint iterations after baking, run `paint.py` with the same
`--awakening` and `--work` paths. Use `--only 01 03` to work on the shield
and mount. Check both the front and gunner views in Stranarus Trench and
the prison. Cycles approximates the bump scale and specular response.

The bakes use a fixed Cycles seed. Coverage, normal and position bakes take
one sample per texel to avoid tiny differences in GPU summation moving the
noise pattern. All bakes use Non-Color data to preserve the positions.
Work files go to `.tmp/awakening_turret` by default.
