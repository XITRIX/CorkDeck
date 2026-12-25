# Included alongside the configured Wine Makefile. Keep the server stubs
# and service implementation in a separate module from sechost's client.
nxscm_src := $(srcdir)/programs/services
nxscm_out := switch2/scm
nxscm_inc := -Iprograms/services -I$(nxscm_src) -Iinclude -I$(srcdir)/include -I$(srcdir)/include/msvcrt -D_UCRT -D__WINESRC__
nxscm_spec := $(srcdir)/horizon-wine/tools/nxscm.spec
nxscm_arch = $(if $(filter i386,$1),i686,$1)-windows
nxscm_objects = $(addprefix $(nxscm_out)/$1/,$(addsuffix .o,services rpc utils svcctl_s))
nxscm_libs = $(foreach lib,rpcrt4 advapi32 userenv setupapi,dlls/$(lib)/$1-windows/lib$(lib).a) \
             libs/winecrt0/$1-windows/libwinecrt0.a libs/compiler-rt/$1-windows/libcompiler-rt.a \
             $(foreach lib,ucrtbase kernel32 ntdll,dlls/$(lib)/$1-windows/lib$(lib).a)

define nxscm_compile
# Wine's ARM64EC NdrServerCall2 calls the handler through an x86-64
# assembly thunk. Generate typed server calls for the hybrid image so
# the request stays native through dispatch and context marshalling.
$(nxscm_out)/$1/svcctl_s.c: $(nxscm_src)/svcctl.idl $(srcdir)/include/wine/svcctl.idl programs/services/svcctl.h tools/widl/widl $(srcdir)/horizon-wine/tools/switch2-scm.mk
	@mkdir -p $$(@D)
	tools/widl/widl $(if $(filter i386,$1),-Oif,-Os) -o $$@ -b $(call nxscm_arch,$1) --nostdinc $(nxscm_inc) $$<
$(nxscm_out)/$1/svcctl_s.o: $(nxscm_out)/$1/svcctl_s.c
$(filter-out %/svcctl_s.o,$(call nxscm_objects,$1)): $(nxscm_out)/$1/%.o: $(nxscm_src)/%.c
$(call nxscm_objects,$1): programs/services/svcctl.h $(nxscm_src)/services.h $(srcdir)/horizon-wine/tools/switch2-scm.mk
	@mkdir -p $$(@D)
	$($1_CC) -c -o $$@ $$(filter %.c,$$^) $(nxscm_inc) -D__WINE_PE_BUILD -DWINE_NX_EMBED_SCM \
	    -target $(call nxscm_arch,$1) --no-default-config -fno-strict-aliasing -ffunction-sections \
	    -fasync-exceptions -gdwarf-4 $(if $(filter i386,$1),-mlong-double-64 -msse2) $($1_CFLAGS)
endef
$(foreach arch,aarch64 arm64ec i386,$(eval $(call nxscm_compile,$(arch))))

$(nxscm_out)/aarch64/nxscm.dll: $(nxscm_spec) $(call nxscm_objects,aarch64) $(call nxscm_objects,arm64ec) $(call nxscm_libs,aarch64)
	tools/winegcc/winegcc -o $@ --wine-objdir . --cc-cmd="$(arm64ec_CC)" -b arm64ec-windows -marm64x \
	    -Wl,--wine-builtin -shared $^ $(arm64ec_LDFLAGS)
$(nxscm_out)/i386/nxscm.dll: $(nxscm_spec) $(call nxscm_objects,i386) $(call nxscm_libs,i386)
	tools/winegcc/winegcc -o $@ --wine-objdir . --cc-cmd="$(i386_CC)" -b i686-windows \
	    -Wl,--wine-builtin -shared $^ $(i386_LDFLAGS)
.PHONY: nxscm
nxscm: $(nxscm_out)/aarch64/nxscm.dll $(nxscm_out)/i386/nxscm.dll $(nxscm_out)/aarch64/sechost.dll

# Use Wine's typed client stubs as well. In particular, OpenSCManager's
# access mask and output handle must not cross the EC varargs boundary.
# Keep the normal Wine build tree's generated clients untouched.
nxscm_client_inc := -Idlls/sechost -I$(srcdir)/dlls/sechost -Iinclude -I$(srcdir)/include -I$(srcdir)/include/msvcrt -D_UCRT -D__WINESRC__
define nxscm_client
$(nxscm_out)/$1/svcctl_c.c: $(srcdir)/dlls/sechost/svcctl.idl $(srcdir)/include/wine/svcctl.idl dlls/sechost/svcctl.h tools/widl/widl $(srcdir)/horizon-wine/tools/switch2-scm.mk
	@mkdir -p $$(@D)
	tools/widl/widl -Os -o $$@ -b $(call nxscm_arch,$1) --nostdinc $(nxscm_client_inc) $$<
$(nxscm_out)/$1/svcctl_c.o: $(nxscm_out)/$1/svcctl_c.c
	$($1_CC) -c -o $$@ $$< $(nxscm_client_inc) $($1_EXTRACFLAGS) $($1_CFLAGS)
endef
$(foreach arch,aarch64 arm64ec,$(eval $(call nxscm_client,$(arch))))
nxscm_clients := $(foreach arch,aarch64 arm64ec,$(addprefix dlls/sechost/$(arch)-windows/,security.o service.o trace.o plugplay_c.o) $(nxscm_out)/$(arch)/svcctl_c.o)
nxscm_client_libs := dlls/kernelbase/aarch64-windows/libkernelbase.a $(filter-out dlls/advapi32/% dlls/userenv/% dlls/setupapi/%,$(call nxscm_libs,aarch64))
$(nxscm_out)/aarch64/sechost.dll: $(srcdir)/dlls/sechost/sechost.spec $(nxscm_clients) $(nxscm_client_libs)
	tools/winegcc/winegcc -o $@ --wine-objdir . --cc-cmd="$(arm64ec_CC)" -b arm64ec-windows -marm64x \
	    -Wl,--wine-builtin -shared $^ -Wl,-delayload,rpcrt4.dll $(arm64ec_LDFLAGS)
