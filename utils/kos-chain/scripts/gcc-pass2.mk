# KallistiOS Toolchain Builder (kos-chain)

__comma:=,
__libgcc=$(foreach item,$(addprefix -,$(subst $(__comma), ,$(precision_modes))) -O,$(shell $(toolchain_path)/bin/$(target)-gcc $(item) -print-file-name=libgcc.a))

$(build_gcc_pass2): build = build-gcc-$(target)-$(gcc_ver)-pass2
$(build_gcc_pass2): logdir
	@echo "+++ Building $(src_dir) to $(build) (pass 2)..."
	-mkdir -p $(build)
	> $(log)
	cd $(build); \
        ../$(src_dir)/configure \
          --target=$(target) \
          --prefix=$(toolchain_path) \
          --with-gnu-as \
          --with-gnu-ld \
          --with-newlib \
          --disable-libssp \
          --enable-threads=$(thread_model) \
          --enable-languages=$(pass2_languages) \
          --enable-checking=release \
          $(cpu_configure_args) \
          $(gcc_pass2_configure_args) \
          $(macos_gcc_configure_args) \
          MAKEINFO=missing \
          CC="$(CC) -std=gnu17" \
          CXX="$(CXX) -std=gnu++14" \
          CFLAGS_FOR_TARGET="$(or $(CFLAGS_FOR_TARGET),-g -O2) -isystem $(kos_base)/include" \
          CXXFLAGS_FOR_TARGET="$(or $(CXXFLAGS_FOR_TARGET),-g -O2) -isystem $(kos_base)/include" \
          CPPFLAGS_FOR_TARGET="$(CPPFLAGS_FOR_TARGET) -isystem $(kos_base)/include" \
          $(static_flag) \
          $(to_log)
	$(MAKE) $(jobs_arg) -C $(build) DESTDIR=$(DESTDIR) $(to_log)
ifdef enable_ada
  ifneq (0,$(enable_ada))
	$(MAKE) $(jobs_arg) -C $(build)/gcc cross-gnattools ada.all.cross DESTDIR=$(DESTDIR) $(to_log)
  endif
endif
	$(MAKE) -C $(build) $(install_mode) DESTDIR=$(DESTDIR) $(to_log)
	for each in $(__libgcc) ; do \
		$(toolchain_path)/bin/$(target)-gcc-ar d $$each fake-kos.o $(to_log) ; \
	done
	$(clean_up)
