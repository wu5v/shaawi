CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Wpedantic -O2
INCLUDES = -Iinclude
ifeq ($(OS),Windows_NT)
LDLIBS ?= -lm
else
LDLIBS ?= -lm -ldl
endif

HEADERS = include/vm.h include/swb_compiler.h include/ast_frontend.h \
          include/ir.h include/ir_backend.h include/ir_c_backend.h include/keywords.h
SRCS = src/shaawi.c src/vm.c src/swb_compiler.c src/ast_frontend.c \
       src/ir.c src/ir_backend.c src/ir_c_backend.c

.PHONY: all clean test ast_test ir_test conformance wasm fuzz
all: shaawi

embed_rt: scripts/embed_rt.c
	$(CC) $(CFLAGS) scripts/embed_rt.c -o $@

include/sw_rt_embedded.h: embed_rt runtime/sw_rt.h
	./embed_rt runtime/sw_rt.h $@

shaawi: $(SRCS) $(HEADERS) include/sw_rt_embedded.h
	$(CC) $(CFLAGS) $(INCLUDES) $(SRCS) -o $@ $(LDLIBS)

vm_test: tests/vm_test.c src/vm.c include/vm.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/vm_test.c src/vm.c -o $@ $(LDLIBS)

ast_test: ast_frontend_test
	./ast_frontend_test

ast_frontend_test: tests/ast_frontend_test.c src/ast_frontend.c include/ast_frontend.h include/keywords.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/ast_frontend_test.c src/ast_frontend.c -o $@ $(LDLIBS)

ir_test: tests/ir_test.c src/ir.c include/ir.h src/ast_frontend.c include/ast_frontend.h include/keywords.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/ir_test.c src/ir.c src/ast_frontend.c -o $@ $(LDLIBS)

ir_e2e_test: tests/ir_e2e_test.c src/ir_backend.c include/ir_backend.h src/ir.c include/ir.h src/ast_frontend.c include/ast_frontend.h include/keywords.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/ir_e2e_test.c src/ir_backend.c src/ir.c src/ast_frontend.c -o $@ $(LDLIBS)


embed_api_test: tests/embed_api_test.c src/shaawi_embed.c include/shaawi_embed.h src/ir_backend.c include/ir_backend.h src/ir.c include/ir.h src/ast_frontend.c include/ast_frontend.h src/vm.c include/vm.h include/keywords.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/embed_api_test.c src/shaawi_embed.c src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c -o $@ $(LDLIBS)

fuzz_test: tests/fuzz_test.c src/shaawi_embed.c include/shaawi_embed.h src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c include/vm.h include/keywords.h
	$(CC) $(CFLAGS) $(INCLUDES) tests/fuzz_test.c src/shaawi_embed.c src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c -o $@ $(LDLIBS)

fuzz: tests/fuzz_test.c src/shaawi_embed.c include/shaawi_embed.h src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c include/vm.h include/keywords.h
	$(CC) -std=c11 -Wall -Wextra -Wpedantic -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(INCLUDES) tests/fuzz_test.c src/shaawi_embed.c src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c -o fuzz_test $(LDLIBS)
	./fuzz_test

wasm:
	mkdir -p web
	emcc -O2 -Iinclude src/shaawi_embed.c src/ir_backend.c src/ir.c src/ast_frontend.c src/vm.c -sEXPORTED_FUNCTIONS='["_shaawi_eval_js","_shaawi_eval_memory","_malloc","_free"]' -sEXPORTED_RUNTIME_METHODS='["UTF8ToString","stringToUTF8","lengthBytesUTF8"]' -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=5MB -sMODULARIZE=1 -sEXPORT_NAME='ShaawiModule' -o web/shaawi.js -lm

conformance: shaawi
	node tests/editor-conformance.js

test: shaawi vm_test ast_frontend_test ir_test ir_e2e_test embed_api_test fuzz_test
	sh scripts/diff-test.sh
	sh scripts/v2-test.sh
	./ast_frontend_test
	./ir_test
	./ir_e2e_test
	./embed_api_test
	./shaawi run /tmp/shaawi-ir-e2e.swb > /tmp/shaawi-ir-e2e.out
	printf 'شاوي\n16\n15\n4\nlist\n15\n20\n30\n40\n40\n2\n' > /tmp/shaawi-ir-e2e.expected
	cmp /tmp/shaawi-ir-e2e.expected /tmp/shaawi-ir-e2e.out
	./vm_test
	./vm_test --write-demo /tmp/shaawi-vm-demo.swb
	./shaawi run /tmp/shaawi-vm-demo.swb > /tmp/shaawi-vm-demo.out
	printf '42\n' > /tmp/shaawi-vm-expected.out
	cmp /tmp/shaawi-vm-expected.out /tmp/shaawi-vm-demo.out
	./shaawi compile examples/hello.shaawi -o /tmp/shaawi-hello.c
	$(CC) $(CFLAGS) /tmp/shaawi-hello.c -o /tmp/shaawi-hello -lm
	/tmp/shaawi-hello > /tmp/shaawi-hello-c.out
	./shaawi compile examples/hello.shaawi -o /tmp/shaawi-hello.swb
	./shaawi run /tmp/shaawi-hello.swb > /tmp/shaawi-hello-swb.out
	printf 'مرحباً بك في شاوي\n42\n' > /tmp/shaawi-hello-swb.expected
	cmp /tmp/shaawi-hello-swb.expected /tmp/shaawi-hello-swb.out
	cmp /tmp/shaawi-hello-swb.expected /tmp/shaawi-hello-c.out
	./shaawi build examples/v2/grades-report.shaawi -o /tmp/shaawi-grades.swb
	./shaawi run /tmp/shaawi-grades.swb > /tmp/shaawi-grades.out
	./shaawi compile examples/v2/grades-report.shaawi -o /tmp/shaawi-grades-bin
	/tmp/shaawi-grades-bin > /tmp/shaawi-grades-c.out
	cmp /tmp/shaawi-grades.out /tmp/shaawi-grades-c.out
	./shaawi build examples/arabic-indic-digits.shaawi -o /tmp/shaawi-arabic-indic.swb
	./shaawi run /tmp/shaawi-arabic-indic.swb > /tmp/shaawi-arabic-indic.out
	printf '123\n45.6\n123\n' > /tmp/shaawi-arabic-indic.expected
	cmp /tmp/shaawi-arabic-indic.expected /tmp/shaawi-arabic-indic.out
	./shaawi examples/v2/persistent-notes.shw > /tmp/shaawi-notes-vm.out
	./shaawi compile examples/v2/persistent-notes.shw -o /tmp/shaawi-notes-bin
	/tmp/shaawi-notes-bin > /tmp/shaawi-notes-c.out
	cmp /tmp/shaawi-notes-vm.out /tmp/shaawi-notes-c.out
	./shaawi examples/v2/users-json.shw > /tmp/shaawi-users-vm.out
	./shaawi compile examples/v2/users-json.shw -o /tmp/shaawi-users-bin
	/tmp/shaawi-users-bin > /tmp/shaawi-users-c.out
	cmp /tmp/shaawi-users-vm.out /tmp/shaawi-users-c.out
	./shaawi examples/v2/try-catch.shw > /tmp/shaawi-try-vm.out
	./shaawi compile examples/v2/try-catch.shw -o /tmp/shaawi-try-bin
	/tmp/shaawi-try-bin > /tmp/shaawi-try-c.out
	cmp /tmp/shaawi-try-vm.out /tmp/shaawi-try-c.out
	./shaawi examples/v2/strings-demo.shw > /tmp/shaawi-str-vm.out
	./shaawi compile examples/v2/strings-demo.shw -o /tmp/shaawi-str-bin
	/tmp/shaawi-str-bin > /tmp/shaawi-str-c.out
	cmp /tmp/shaawi-str-vm.out /tmp/shaawi-str-c.out
	./shaawi examples/v2/namespaces-demo.shw > /tmp/shaawi-ns-vm.out
	./shaawi compile examples/v2/namespaces-demo.shw -o /tmp/shaawi-ns-bin
	/tmp/shaawi-ns-bin > /tmp/shaawi-ns-c.out
	cmp /tmp/shaawi-ns-vm.out /tmp/shaawi-ns-c.out
	./fuzz_test
	./shaawi examples/v2/throw-demo.shw > /tmp/shaawi-throw-vm.out
	./shaawi compile examples/v2/throw-demo.shw -o /tmp/shaawi-throw-bin
	/tmp/shaawi-throw-bin > /tmp/shaawi-throw-c.out
	cmp /tmp/shaawi-throw-vm.out /tmp/shaawi-throw-c.out
	./shaawi examples/v2/stdlib-math-list.shw > /tmp/shaawi-sml-vm.out
	./shaawi compile examples/v2/stdlib-math-list.shw -o /tmp/shaawi-sml-bin
	/tmp/shaawi-sml-bin > /tmp/shaawi-sml-c.out
	cmp /tmp/shaawi-sml-vm.out /tmp/shaawi-sml-c.out
	rm -f /tmp/shaawi_notes_demo.txt /tmp/shaawi_users_demo.json /tmp/shaawi-notes-bin /tmp/shaawi-users-bin /tmp/shaawi-try-bin /tmp/shaawi-str-bin /tmp/shaawi-ns-bin /tmp/shaawi-throw-bin /tmp/shaawi-sml-bin
	@echo "All Shaawi tests passed."

clean:
	rm -f shaawi embed_rt embed_api_test fuzz_test include/sw_rt_embedded.h vm_test ast_frontend_test ir_test ir_e2e_test
