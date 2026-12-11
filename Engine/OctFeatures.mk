# Parts of Octave a game can leave out of its engine library
# (Source/Engine/EngineFeatures.h says what each is). Included by
# Makefile_GCN and Makefile_Wii, and by a game's makefile, which turns a part
# off by setting OCT_<NAME> := 0 before including this.
#
# Gives:
#   OCT_<NAME>    1 (in) or 0 (left out), for each part, exported
#   OCT_VARIANT   the library's folder suffix: _no<tag> for each part left out
#                 that's in by default, _with<tag> for each put in that's out by
#                 default (Build/GCN_nophysics_withnav..., beside the default one,
#                 so games built either way share one checkout); empty with all
#                 at their defaults
#   OCT_DEFINES   -DOCT_<NAME>=0/1 for each, for the compiler

# NAME:tag:default, in the order the folder's name lists them. (The first three
# keep their old tags, so existing libraries keep their folders.) Off by default
# (0): the parts few GameCube games use, which cost the console most -- about
# 445 KB of code and 466 KB of static memory together (EngineFeatures.h).
OCT_FEATURES	:=	PHYSICS:physics:1 NAVIGATION:nav:0 VORBIS:vorbis:1 NETWORK:net:0 VIDEO:video:0 \
			SPLINES:splines:0 SKELETAL:skeletal:1 PARTICLES:particles:1 INSTANCING:instancing:0 \
			TEXT3D:text3d:0 UI_EXTRAS:uiextras:1 CONSOLE:console:0 STATS:stats:0 LUA:lua:1

oct_name	=	$(word 1,$(subst :, ,$(1)))
oct_tag		=	$(word 2,$(subst :, ,$(1)))
oct_default	=	$(word 3,$(subst :, ,$(1)))
oct_empty	:=
oct_space	:=	$(oct_empty) $(oct_empty)

$(foreach f,$(OCT_FEATURES),$(eval OCT_$(call oct_name,$(f)) ?= $(call oct_default,$(f))))
export $(foreach f,$(OCT_FEATURES),OCT_$(call oct_name,$(f)))

oct_suffix	=	$(if $(filter $(call oct_default,$(1)),$(OCT_$(call oct_name,$(1)))),,$(if $(filter 0,$(OCT_$(call oct_name,$(1)))),_no,_with)$(call oct_tag,$(1)))
OCT_VARIANT	:=	$(subst $(oct_space),,$(foreach f,$(OCT_FEATURES),$(call oct_suffix,$(f))))
OCT_DEFINES	:=	$(foreach f,$(OCT_FEATURES),-DOCT_$(call oct_name,$(f))=$(OCT_$(call oct_name,$(f))))
