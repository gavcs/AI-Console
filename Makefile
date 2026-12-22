# Makefile — AI Console (Qt6, macOS)
# Sources live in src/, headers in include/.

# --- Qt location & host tools ---
# Homebrew's Qt by default. Any other Qt 6 install works too, e.g. the official
# build that `make dmg` uses for releases:  make QT_PREFIX=~/Qt/6.8.3/macos
QT_PREFIX  ?= $(shell brew --prefix qt 2>/dev/null)
QMAKE      := $(QT_PREFIX)/bin/qmake
QT_HEADERS := $(shell $(QMAKE) -query QT_INSTALL_HEADERS)
QT_LIBS    := $(shell $(QMAKE) -query QT_INSTALL_LIBS)
QT_LIBEXEC := $(shell $(QMAKE) -query QT_INSTALL_LIBEXECS)
MOC        := $(QT_LIBEXEC)/moc

# --- Release options (used by packaging/make_app.sh; empty = this Mac only) ---
# ARCHS="arm64 x86_64" builds one binary for both kinds of Mac; MACOS_MIN is the
# oldest macOS it is built for.
ARCHS     ?=
MACOS_MIN ?=
TARGET_FLAGS := $(foreach a,$(ARCHS),-arch $(a)) $(if $(MACOS_MIN),-mmacosx-version-min=$(MACOS_MIN))
# More -D options for the compiler. make_app.sh uses it to compile in where the
# Python runtime is downloaded from (AI_CONSOLE_RUNTIME_URL, _SHA256, _SIZE;
# see src/Runtime.cpp), e.g.
#   EXTRA_DEFINES='-DAI_CONSOLE_RUNTIME_URL=\"https://...\" -DAI_CONSOLE_RUNTIME_SIZE=123'
EXTRA_DEFINES ?=

# --- Project layout (the directories can be moved, so a release build does
# not mix its objects with those of a development build) ---
SRC_DIR := src
INC_DIR := include
OBJ_DIR ?= obj
MOC_DIR ?= moc
BIN_DIR ?= bin
TARGET  := $(BIN_DIR)/ai_console

# --- Toolchain flags ---
# Headers are found both ways Qt installs them: Homebrew links them into
# include/, the official build keeps them only inside the frameworks.
QT_MODULES := QtCore QtGui QtWidgets QtNetwork
CXX      := clang++
CXXFLAGS := -std=c++17 -fPIC -Wall $(TARGET_FLAGS) $(EXTRA_DEFINES) -include $(INC_DIR)/QtCompat.h \
            -I. -I$(INC_DIR) \
            -F$(QT_LIBS) \
            -I$(QT_HEADERS) \
            $(foreach m,$(QT_MODULES),-I$(QT_HEADERS)/$(m) -I$(QT_LIBS)/$(m).framework/Headers)
# Write a .d file next to each object listing the headers it included, so that
# editing a header rebuilds everything that uses it. Without this, objects
# built against different versions of a header get linked together and the app
# crashes at runtime.
DEPFLAGS := -MMD -MP
LDFLAGS  := $(TARGET_FLAGS) -Wl,-headerpad_max_install_names -F$(QT_LIBS) -Wl,-rpath,$(QT_LIBS) \
            -framework QtWidgets -framework QtGui -framework QtNetwork -framework QtCore

# The flags the objects in OBJ_DIR were compiled with. The file is rewritten
# only when they change (another Qt, ARCHS, MACOS_MIN or EXTRA_DEFINES), and
# every object depends on it, so objects compiled with different flags are
# never linked together.
FLAGS_STAMP := $(OBJ_DIR)/compile_flags.txt
FLAGS_NOW   := $(CXX) $(CXXFLAGS)
$(shell mkdir -p '$(OBJ_DIR)' && printf '%s\n' '$(FLAGS_NOW)' | cmp -s - '$(FLAGS_STAMP)' || \
        printf '%s\n' '$(FLAGS_NOW)' > '$(FLAGS_STAMP)')

# --- Sources / objects ---
SRCS := $(wildcard $(SRC_DIR)/*.cpp)
OBJS := $(patsubst $(SRC_DIR)/%.cpp,$(OBJ_DIR)/%.o,$(SRCS))

# Headers that contain Q_OBJECT need moc. Detected automatically.
MOC_HDRS := $(shell grep -l Q_OBJECT $(INC_DIR)/*.h)
MOC_GEN  := $(patsubst $(INC_DIR)/%.h,$(MOC_DIR)/moc_%.cpp,$(MOC_HDRS))
MOC_OBJS := $(patsubst $(MOC_DIR)/%.cpp,$(MOC_DIR)/%.o,$(MOC_GEN))

# --- Rules ---
all: $(TARGET)

$(TARGET): $(OBJS) $(MOC_OBJS) | $(BIN_DIR)
	$(CXX) $(OBJS) $(MOC_OBJS) $(LDFLAGS) -o $@

# Compile a normal source from src/
$(OBJ_DIR)/%.o: $(SRC_DIR)/%.cpp | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

# Generate a moc source from a Q_OBJECT header in include/
$(MOC_DIR)/moc_%.cpp: $(INC_DIR)/%.h | $(MOC_DIR)
	$(MOC) $< -o $@

# Compile a generated moc source
$(MOC_DIR)/%.o: $(MOC_DIR)/%.cpp
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) -c $< -o $@

$(OBJ_DIR) $(MOC_DIR) $(BIN_DIR):
	mkdir -p $@

run: $(TARGET)
	./$(TARGET)

# --- Tests ---------------------------------------------------------------
# A headless driver (tests/chat_driver.cpp) linked against the app's own
# objects, minus main.o. It drives ChatPage under QT_QPA_PLATFORM=offscreen.
TEST_BIN         := $(BIN_DIR)/chat_driver
APP_OBJS_NO_MAIN := $(filter-out $(OBJ_DIR)/main.o,$(OBJS)) $(MOC_OBJS)

SESSION_TEST_BIN := $(BIN_DIR)/session_driver
FORMAT_TEST_BIN  := $(BIN_DIR)/format_driver

$(TEST_BIN) $(SESSION_TEST_BIN) $(FORMAT_TEST_BIN): $(BIN_DIR)/%: tests/%.cpp tests/temp_data.h $(APP_OBJS_NO_MAIN) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< $(APP_OBJS_NO_MAIN) $(LDFLAGS) -o $@

# The Python runtime installer on its own (tests/runtime_checks.sh).
RUNTIME_TEST_BIN := $(BIN_DIR)/runtime_driver
$(RUNTIME_TEST_BIN): tests/runtime_driver.cpp tests/temp_data.h $(INC_DIR)/Runtime.h $(OBJ_DIR)/Runtime.o $(MOC_DIR)/moc_Runtime.o $(FLAGS_STAMP) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< $(OBJ_DIR)/Runtime.o $(MOC_DIR)/moc_Runtime.o $(LDFLAGS) -o $@

test: $(TEST_BIN) $(SESSION_TEST_BIN) $(FORMAT_TEST_BIN) $(RUNTIME_TEST_BIN)
	bash tests/run_tests.sh $(TEST_BIN)

# --- Release ---------------------------------------------------------------
# A self-contained AI Console.app (Qt, the python/ scripts and a Python with
# mcp installed, all inside) and a DMG to hand out. See packaging/make_app.sh.
# The tool that draws the app icon (Style.h's logo) for the release build.
$(BIN_DIR)/make_icon: packaging/make_icon.cpp $(FLAGS_STAMP) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $(DEPFLAGS) $< $(LDFLAGS) -o $@

-include $(BIN_DIR)/make_icon.d

# Apple containers' helper (vm/, Swift: Apple silicon, the macOS 26 SDK; the
# Command Line Tools are enough). Signed with the virtualization entitlement it
# needs to start a VM. Optional: without it the code runner uses Docker or Seatbelt.
VM_HELPER := $(BIN_DIR)/aiconsole-vm

vm: $(VM_HELPER)

$(VM_HELPER): vm/Package.swift vm/Sources/aiconsole-vm/main.swift vm/aiconsole-vm.entitlements
	@mkdir -p $(BIN_DIR)
	cd vm && swift build -c release --arch arm64
	cp "$$(cd vm && swift build -c release --arch arm64 --show-bin-path)/aiconsole-vm" $@
	strip -x $@
	codesign --force --sign - --entitlements vm/aiconsole-vm.entitlements $@

app:
	bash packaging/make_app.sh app

dmg:
	bash packaging/make_app.sh dmg

clean:
	rm -rf $(OBJ_DIR) $(MOC_DIR) $(BIN_DIR) dist vm/.build

# Header dependencies recorded by DEPFLAGS (absent on the first build).
-include $(OBJS:.o=.d) $(MOC_OBJS:.o=.d)

# A change to the build flags invalidates every object.
$(OBJS) $(MOC_OBJS): Makefile $(FLAGS_STAMP)

# Keep generated moc sources so they aren't regenerated on every build.
.SECONDARY: $(MOC_GEN)

.PHONY: all run clean test app dmg vm
