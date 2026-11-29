# ============================================================================
#  NeteaseMusic - 项目级额外配置
#
#  为什么单独放一个文件：
#    config.pri 是 Momentics IDE 自动生成的，你在 IDE 里刷新项目/加文件时
#    它会被整个重写。所以「需要长期保留」的配置放这里，再由 .pro 引入。
#
#  （以下规则全部继承自 BBTieba 的实测经验，改动前先读注释）
# ============================================================================

# ---------------------------------------------------------------------------
# 1) 逻辑层源文件（src/nm 下全是纯 Qt，可在桌面 Qt 上编译测试）
#
#    qmake 的三个坑（都有实测依据）：
#      a) contains(SOURCES, NmJson.cpp) 匹配不到 $$BASEDIR/src/nm/util/NmJson.cpp。
#         qmake 的 contains() 是「未锚定的整串正则匹配」，必须写
#         .*NmJson\.cpp.* 才可靠；
#      b) $$files() 返回反斜杠路径，而 config.pri 里是正斜杠，字符串不同
#         会被当成两个文件，所以先统一成正斜杠；
#      c) $$unique() 在 Qt 4.8 这套 qmake 里是 no-op，不能用来去重。
#
#    结论：逐个文件判断，只追加缺失的那些。
# ---------------------------------------------------------------------------
NM_EXISTING_SOURCES = $$replace(SOURCES, \\\\, /)
NM_EXISTING_HEADERS = $$replace(HEADERS, \\\\, /)

NM_LAYER_SOURCES = \
    $$files($$BASEDIR/src/nm/util/*.cpp) \
    $$files($$BASEDIR/src/nm/net/*.cpp) \
    $$files($$BASEDIR/src/nm/session/*.cpp) \
    $$files($$BASEDIR/src/nm/model/*.cpp) \
    $$files($$BASEDIR/src/nm/api/*.cpp) \
    $$files($$BASEDIR/src/update/*.cpp) \
    $$quote($$BASEDIR/src/MusicController.cpp)

NM_LAYER_HEADERS = \
    $$files($$BASEDIR/src/nm/util/*.hpp) \
    $$files($$BASEDIR/src/nm/net/*.hpp) \
    $$files($$BASEDIR/src/nm/session/*.hpp) \
    $$files($$BASEDIR/src/nm/model/*.hpp) \
    $$files($$BASEDIR/src/nm/api/*.hpp) \
    $$files($$BASEDIR/src/update/*.hpp) \
    $$quote($$BASEDIR/src/MusicController.hpp)

SOURCES = $$NM_EXISTING_SOURCES
HEADERS = $$NM_EXISTING_HEADERS

NM_ADDED_SOURCES =
for(NM_FILE, NM_LAYER_SOURCES) {
    # basename() 必须内联进 contains()：qmake 的 for() 变量在函数参数里是
    # 提前展开的，先赋给中间变量会拿到列表最后一个值。
    !contains(SOURCES, .*$$basename(NM_FILE).*) {
        SOURCES += $$NM_FILE
        NM_ADDED_SOURCES += X
    }
}

for(NM_FILE, NM_LAYER_HEADERS) {
    !contains(HEADERS, .*$$basename(NM_FILE).*) {
        HEADERS += $$NM_FILE
    }
}

message(NeteaseMusic: append.pri added $$size(NM_ADDED_SOURCES) source(s); total sources = $$size(SOURCES))

# English fallback catalog. Chinese uses the original source strings.
TRANSLATIONS += $$quote($$BASEDIR/translations/NeteaseMusic_en.ts)

# ---------------------------------------------------------------------------
# 1b) 二维码生成（扫码登录用）
#
#     qrcodegen（Project Nayuki，MIT）是纯 C 实现，不用 malloc，只靠调用方
#     给的缓冲区，没有额外依赖。子目录里的文件扫不到（上面只通配 util/*.cpp），
#     所以单独列出来。
#
#     ★★ 为什么扩展名是 .cpp 而不是 .c（实测踩过）：
#        本项目开了预编译头，qmake 会给【每一个】源文件都加
#        -include precompiled.h，而那是 C++ 头。用 C 编译器编 .c 就会
#        在处理 precompiled.h 时炸掉：
#            qnamespace.h:54: error: unknown type name 'namespace'
#        改名成 .cpp 走 C++ 编译器即可 —— qrcodegen.h 里已经有
#        extern "C" 包裹，链接符号不受影响。
# ---------------------------------------------------------------------------
# ★ config.pri 是 Momentics IDE 自动生成的，刷新项目后它也会把 qrcodegen.cpp
#   写进 SOURCES。这里必须先判重再追加，否则 SOURCES 出现两份 → 链接时报
#   multiple definition of `qrcodegen_*`。contains() 是未锚定的整串正则匹配。
!contains(SOURCES, .*qrcodegen.*) {
    SOURCES += $$quote($$BASEDIR/src/nm/util/qrcodegen/qrcodegen.cpp)
}

# ---------------------------------------------------------------------------
# 2) 头文件搜索路径：代码里用 #include "net/NmHttpClient.hpp" 这种相对
#    src/nm 的写法，所以要把 src/nm 和 src 都加进来。
# ---------------------------------------------------------------------------
INCLUDEPATH += \
    $$quote($$BASEDIR/src) \
    $$quote($$BASEDIR/src/nm)

# ---------------------------------------------------------------------------
# 3) zlib：网易接口会返回 gzip 压缩的响应，Qt 4.8 不会自动解压。
#    BB10 目标系统自带 libz，链上即可。
#    代码用 NM_HAVE_ZLIB 宏控制，未定义时不发 Accept-Encoding。
#    如果链接报 cannot find -lz，把下面两行注释掉即可（功能不受影响）。
# ---------------------------------------------------------------------------
DEFINES += NM_HAVE_ZLIB
LIBS += -lz

# ---------------------------------------------------------------------------
# 3b) bb.multimedia：QML 里的 MediaPlayer 控件需要。
#     （官方 AudioPlayer 示例即使只用 QML MediaPlayer 也链了它）
# ---------------------------------------------------------------------------
LIBS += -lbbmultimedia

# ---------------------------------------------------------------------------
# 3c) bb.system：bb::system::SystemToast（notifyError 的轻提示）
#     ★ 没有它链接会报 undefined reference to bb::system::SystemToast
# ---------------------------------------------------------------------------
LIBS += -lbbsystem

# GitHub Releases and the BAR file picker.
LIBS += -lbb -lbbdata -lbbcascadespickers -lcurl -lssl -lcrypto

# ---------------------------------------------------------------------------
# 4) Qt 模块
#    network：QNetworkAccessManager 等
#    gui    ：QImage —— 封面下载后要缩成小图再落盘（列表滑动流畅度的关键）
# ---------------------------------------------------------------------------
QT += network gui

# ---------------------------------------------------------------------------
# 5) 中间文件位置（默认会跑到工程外面去，既污染工作区又清不干净）
# ---------------------------------------------------------------------------
OBJECTS_DIR = $$PWD/.obj
MOC_DIR     = $$PWD/.moc
RCC_DIR     = $$PWD/.rcc
UI_DIR      = $$PWD/.ui

# ---------------------------------------------------------------------------
# 6) 编译告警
# ---------------------------------------------------------------------------
QMAKE_CXXFLAGS += -Wall
