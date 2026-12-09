#-------------------------------------------------------------------------------
# UForce: GeForce NOW en la Wii U (fase 3: sesion, biblioteca, video, sonido, controles y vibracion). Plantilla de wut.
# Compilar: C:\devkitPro\msys2\usr\bin\bash.exe -lc "make -C /c/wiiu-projects/wup-UForce/wiiu/uforce"
#-------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
$(error "Please set DEVKITPRO in your environment. export DEVKITPRO=<path to>/devkitpro")
endif

TOPDIR ?= $(CURDIR)

APP_NAME	:= UForce
APP_SHORTNAME	:= UForce
APP_AUTHOR	:= UForce
# icono y pantallas de arranque (los dibuja tools/arte/hacer_arte.py)
APP_ICON	:= $(TOPDIR)/meta/icon.png
APP_TV_SPLASH	:= $(TOPDIR)/meta/splash_tv.png
APP_DRC_SPLASH	:= $(TOPDIR)/meta/splash_drc.png

include $(DEVKITPRO)/wut/share/wut_rules

TARGET		:=	uforce
BUILD		:=	build
SOURCES		:=	source source/rtc
DATA		:=
INCLUDES	:=	include
CONTENT		:=

CFLAGS	:=	-g -Wall -O2 -ffunction-sections $(MACHDEP)
CFLAGS	+=	$(INCLUDE) -I$(PORTLIBS_PATH)/ppc/include/freetype2 -D__WIIU__ -D__WUT__ -DCURL_STATICLIB
CXXFLAGS	:= $(CFLAGS)
ASFLAGS	:=	-g $(ARCH)
LDFLAGS	=	-g $(ARCH) $(RPXSPECS) -Wl,-Map,$(notdir $*.map)

LIBS	:=	-lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lfreetype -lpng -lbz2 -lbrotlidec -lbrotlicommon -lz -lopus -lwut -lm
# wiiu/libs/wiiu va primero: la mbedTLS y el curl de GreenU (ver wiiu/libs/build_wiiu.sh)
LIBDIRS	:=	$(TOPDIR)/../libs/wiiu $(PORTLIBS) $(WUT_ROOT)

ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT	:=	$(CURDIR)/$(TARGET)
export TOPDIR	:=	$(CURDIR)
export VPATH	:=	$(foreach dir,$(SOURCES),$(CURDIR)/$(dir)) \
			$(foreach dir,$(DATA),$(CURDIR)/$(dir))
export DEPSDIR	:=	$(CURDIR)/$(BUILD)

CFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES	:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES		:=	$(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))
BINFILES	:=	$(foreach dir,$(DATA),$(notdir $(wildcard $(dir)/*.*)))

ifeq ($(strip $(CPPFILES)),)
	export LD	:=	$(CC)
else
	export LD	:=	$(CXX)
endif

export OFILES_BIN	:=	$(addsuffix .o,$(BINFILES))
export OFILES_SRC	:=	$(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES		:=	$(OFILES_BIN) $(OFILES_SRC)
export HFILES_BIN	:=	$(addsuffix .h,$(subst .,_,$(BINFILES)))

export INCLUDE	:=	$(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
			$(foreach dir,$(LIBDIRS),-I$(dir)/include) \
			-I$(CURDIR)/$(BUILD)

export LIBPATHS	:=	$(foreach dir,$(LIBDIRS),-L$(dir)/lib)

.PHONY: $(BUILD) clean all

all: $(BUILD)

$(BUILD):
	@$(shell [ ! -d $(BUILD) ] && mkdir -p $(BUILD))
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).wuhb $(TARGET).rpx $(TARGET).elf

else
.PHONY:	all

DEPENDS	:=	$(OFILES:.o=.d)

all	:	$(OUTPUT).wuhb

$(OUTPUT).wuhb	:	$(OUTPUT).rpx
$(OUTPUT).rpx	:	$(OUTPUT).elf
$(OUTPUT).elf	:	$(OFILES)

$(OFILES_SRC)	: $(HFILES_BIN)

-include $(DEPENDS)

endif
