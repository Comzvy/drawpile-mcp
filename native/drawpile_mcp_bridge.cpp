// Drawpile Android Embedded MCP Bridge (libdrawpile_mcp_arm64-v8a.so)
// Targets Drawpile 2.3.1 (arm64-v8a, Qt 5.15.7, Android) — Zero Shizuku

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <map>
#include <memory>
#include <set>
#include <signal.h>
#include <string>
#include <vector>

#include <android/log.h>
#include <jni.h>

#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, "DrawpileMCP", __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "DrawpileMCP", __VA_ARGS__)

// ============================================================================
// Minimal Pure C++17 JSON Parser & Serializer (zero Qt ABI risk)
// ============================================================================
namespace json {

struct Value;
using Array = std::vector<Value>;
using Object = std::map<std::string, Value>;

struct Value {
    enum Type { Null, Bool, Number, String, ArrayT, ObjectT };
    Type type = Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    Array a;
    Object o;

    Value() = default;
    Value(std::nullptr_t) : type(Null) {}
    Value(bool v) : type(Bool), b(v) {}
    Value(int v) : type(Number), n(static_cast<double>(v)) {}
    Value(uint32_t v) : type(Number), n(static_cast<double>(v)) {}
    Value(double v) : type(Number), n(v) {}
    Value(const char *v) : type(String), s(v ? v : "") {}
    Value(std::string v) : type(String), s(std::move(v)) {}
    Value(Array v) : type(ArrayT), a(std::move(v)) {}
    Value(Object v) : type(ObjectT), o(std::move(v)) {}

    bool is_null() const { return type == Null; }
    bool is_bool() const { return type == Bool; }
    bool is_number() const { return type == Number; }
    bool is_string() const { return type == String; }
    bool is_array() const { return type == ArrayT; }
    bool is_object() const { return type == ObjectT; }

    std::string as_string(const std::string &def = "") const {
        return type == String ? s : def;
    }
    double as_double(double def = 0.0) const {
        return type == Number ? n : def;
    }
    int as_int(int def = 0) const {
        return type == Number ? static_cast<int>(n) : def;
    }
    bool as_bool(bool def = false) const {
        return type == Bool ? b : def;
    }
    const Value &get(const std::string &k) const {
        static const Value null_val;
        if (type != ObjectT) return null_val;
        auto it = o.find(k);
        return it == o.end() ? null_val : it->second;
    }
    bool has(const std::string &k) const {
        return type == ObjectT && o.find(k) != o.end();
    }
};

static void escape_str(const std::string &in, std::string &out) {
    out.push_back('"');
    for (unsigned char c : in) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    out.push_back('"');
}

static void dump_impl(const Value &v, std::string &out) {
    switch (v.type) {
        case Value::Null: out += "null"; break;
        case Value::Bool: out += (v.b ? "true" : "false"); break;
        case Value::Number: {
            if (std::isnan(v.n) || std::isinf(v.n)) {
                out += "null";
            } else if (v.n == std::floor(v.n) && std::fabs(v.n) < 1e15) {
                char buf[32];
                snprintf(buf, sizeof(buf), "%lld", static_cast<long long>(v.n));
                out += buf;
            } else {
                char buf[64];
                snprintf(buf, sizeof(buf), "%.6g", v.n);
                out += buf;
            }
            break;
        }
        case Value::String: escape_str(v.s, out); break;
        case Value::ArrayT: {
            out.push_back('[');
            for (size_t i = 0; i < v.a.size(); ++i) {
                if (i) out.push_back(',');
                dump_impl(v.a[i], out);
            }
            out.push_back(']');
            break;
        }
        case Value::ObjectT: {
            out.push_back('{');
            bool first = true;
            for (const auto &kv : v.o) {
                if (!first) out.push_back(',');
                first = false;
                escape_str(kv.first, out);
                out.push_back(':');
                dump_impl(kv.second, out);
            }
            out.push_back('}');
            break;
        }
    }
}

inline std::string dump(const Value &v) {
    std::string out;
    dump_impl(v, out);
    return out;
}

class Parser {
    const std::string &src;
    size_t pos = 0;

    void skip_ws() {
        while (pos < src.size() && std::isspace(static_cast<unsigned char>(src[pos]))) ++pos;
    }

    bool parse_string(std::string &out) {
        if (pos >= src.size() || src[pos] != '"') return false;
        ++pos;
        while (pos < src.size()) {
            char c = src[pos++];
            if (c == '"') return true;
            if (c == '\\') {
                if (pos >= src.size()) return false;
                char e = src[pos++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        if (pos + 4 > src.size()) return false;
                        unsigned int cp = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = src[pos++];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (h - 'A' + 10);
                            else return false;
                        }
                        if (cp < 0x80) {
                            out.push_back(static_cast<char>(cp));
                        } else if (cp < 0x800) {
                            out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        } else {
                            out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                            out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                            out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
                        }
                        break;
                    }
                    default: out.push_back(e); break;
                }
            } else {
                out.push_back(c);
            }
        }
        return false;
    }

public:
    explicit Parser(const std::string &s) : src(s) {}

    bool parse(Value &out) {
        skip_ws();
        if (pos >= src.size()) return false;
        char c = src[pos];
        if (c == 'n' && src.compare(pos, 4, "null") == 0) {
            pos += 4;
            out = Value(nullptr);
            return true;
        }
        if (c == 't' && src.compare(pos, 4, "true") == 0) {
            pos += 4;
            out = Value(true);
            return true;
        }
        if (c == 'f' && src.compare(pos, 5, "false") == 0) {
            pos += 5;
            out = Value(false);
            return true;
        }
        if (c == '"') {
            std::string s;
            if (!parse_string(s)) return false;
            out = Value(std::move(s));
            return true;
        }
        if (c == '[') {
            ++pos;
            Array arr;
            skip_ws();
            if (pos < src.size() && src[pos] == ']') {
                ++pos;
                out = Value(std::move(arr));
                return true;
            }
            while (pos < src.size()) {
                Value item;
                if (!parse(item)) return false;
                arr.push_back(std::move(item));
                skip_ws();
                if (pos < src.size() && src[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < src.size() && src[pos] == ']') {
                    ++pos;
                    out = Value(std::move(arr));
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '{') {
            ++pos;
            Object obj;
            skip_ws();
            if (pos < src.size() && src[pos] == '}') {
                ++pos;
                out = Value(std::move(obj));
                return true;
            }
            while (pos < src.size()) {
                skip_ws();
                std::string key;
                if (!parse_string(key)) return false;
                skip_ws();
                if (pos >= src.size() || src[pos] != ':') return false;
                ++pos;
                Value val;
                if (!parse(val)) return false;
                obj[std::move(key)] = std::move(val);
                skip_ws();
                if (pos < src.size() && src[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (pos < src.size() && src[pos] == '}') {
                    ++pos;
                    out = Value(std::move(obj));
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
            char *endp = nullptr;
            double d = std::strtod(src.c_str() + pos, &endp);
            if (endp == src.c_str() + pos) return false;
            pos = static_cast<size_t>(endp - src.c_str());
            out = Value(d);
            return true;
        }
        return false;
    }
};

inline bool parse(const std::string &s, Value &out) {
    Parser p(s);
    return p.parse(out);
}

}  // namespace json

// ============================================================================
// Binary-Compatible Qt5 (5.15.7) Minimal Declarations (ARM64 LP64 ABI)
// ============================================================================
namespace Qt {
enum AspectRatioMode { IgnoreAspectRatio = 0, KeepAspectRatio = 1, KeepAspectRatioByExpanding = 2 };
enum TransformationMode { FastTransformation = 0, SmoothTransformation = 1 };
enum GlobalColor { color0, color1, black, white, darkGray, gray, lightGray, red, green, blue, cyan, magenta, yellow, darkRed, darkGreen, darkBlue, darkCyan, darkMagenta, darkYellow, transparent };
enum PenStyle { NoPen = 0, SolidLine = 1 };
enum PenCapStyle { FlatCap = 0x00, SquareCap = 0x10, RoundCap = 0x20 };
enum PenJoinStyle { MiterJoin = 0x00, BevelJoin = 0x40, RoundJoin = 0x80 };
enum BrushStyle { NoBrush = 0, SolidPattern = 1 };
enum FillRule { OddEvenFill = 0, WindingFill = 1 };
enum AlignmentFlag { AlignLeft = 0x0001, AlignRight = 0x0002, AlignHCenter = 0x0004, AlignTop = 0x0020, AlignBottom = 0x0040, AlignVCenter = 0x0080, AlignCenter = 0x0084 };
enum TextFlag { TextWordWrap = 0x1000 };
enum TimerType { PreciseTimer = 0, CoarseTimer = 1, VeryCoarseTimer = 2 };
enum FindChildOption { FindDirectChildrenOnly = 0x0, FindChildrenRecursively = 0x1 };
enum ImageConversionFlag { AutoColor = 0x00000000 };
enum SizeMode { AbsoluteSize = 0, RelativeSize = 1 };
enum ApplicationState { ApplicationSuspended = 0, ApplicationHidden = 1, ApplicationInactive = 2, ApplicationActive = 4 };
}  // namespace Qt

namespace QEventLoop {
enum ProcessEventsFlag { AllEvents = 0x00 };
}

template <typename Enum>
struct QFlags {
    int i;
    QFlags() : i(0) {}
    QFlags(Enum e) : i(static_cast<int>(e)) {}
    QFlags(int v) : i(v) {}
};

struct QArrayData {
    int ref;
    int size;
    uint32_t alloc : 31;
    uint32_t capacityReserved : 1;
    ptrdiff_t offset;
    static void deallocate(QArrayData *data, size_t objectSize, size_t alignment);
    static QArrayData shared_null[2];
};

struct QByteArray {
    QArrayData *d;
    QByteArray() : d(QArrayData::shared_null) {}
    QByteArray(const char *data, int size = -1);
    QByteArray(const QByteArray &o) : d(o.d) {
        if (d->ref > 0) __atomic_add_fetch(&d->ref, 1, __ATOMIC_RELAXED);
    }
    ~QByteArray() {
        if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
            QArrayData::deallocate(d, 1, 8);
        }
    }
    QByteArray &operator=(const QByteArray &o) {
        if (this != &o) {
            if (o.d->ref > 0) __atomic_add_fetch(&o.d->ref, 1, __ATOMIC_RELAXED);
            if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
                QArrayData::deallocate(d, 1, 8);
            }
            d = o.d;
        }
        return *this;
    }
    const char *constData() const { return reinterpret_cast<const char *>(d) + d->offset; }
    int size() const { return d->size; }
    QByteArray toBase64() const;
};

struct QString {
    QArrayData *d;
    static QString fromUtf8_helper(const char *str, int size);
    QByteArray toUtf8() const;

    QString() : d(QArrayData::shared_null) {}
    QString(const char *utf8) {
        if (utf8) {
            QString tmp = fromUtf8_helper(utf8, static_cast<int>(std::strlen(utf8)));
            d = tmp.d;
            tmp.d = QArrayData::shared_null;
        } else {
            d = QArrayData::shared_null;
        }
    }
    QString(const std::string &s) {
        QString tmp = fromUtf8_helper(s.data(), static_cast<int>(s.size()));
        d = tmp.d;
        tmp.d = QArrayData::shared_null;
    }
    QString(const QString &o) : d(o.d) {
        if (d->ref > 0) __atomic_add_fetch(&d->ref, 1, __ATOMIC_RELAXED);
    }
    ~QString() {
        if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
            QArrayData::deallocate(d, 2, 8);
        }
    }
    QString &operator=(const QString &o) {
        if (this != &o) {
            if (o.d->ref > 0) __atomic_add_fetch(&o.d->ref, 1, __ATOMIC_RELAXED);
            if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
                QArrayData::deallocate(d, 2, 8);
            }
            d = o.d;
        }
        return *this;
    }
    std::string toStd() const {
        QByteArray ba = toUtf8();
        return std::string(ba.constData(), static_cast<size_t>(ba.size()));
    }
};

struct QListData {
    struct Data {
        int ref;
        int alloc;
        int begin;
        int end;
        void *array[1];
    };
    static Data shared_null;
    static void dispose(Data *d);
};

template <typename T>
struct QList {
    QListData::Data *d;
    QList() : d(&QListData::shared_null) {}
    ~QList() {
        if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
            QListData::dispose(d);
        }
    }
    int size() const { return d->end - d->begin; }
    bool isEmpty() const { return d->end == d->begin; }
    T at(int i) const { return reinterpret_cast<T>(d->array[d->begin + i]); }
};

template <typename T>
struct QVector {
    QArrayData *d;
    QVector() : d(QArrayData::shared_null) {}
    ~QVector() {
        if (d->ref >= 0 && __atomic_sub_fetch(&d->ref, 1, __ATOMIC_ACQ_REL) == 0) {
            T *arr = reinterpret_cast<T *>(reinterpret_cast<char *>(d) + d->offset);
            for (int i = 0; i < d->size; ++i) arr[i].~T();
            QArrayData::deallocate(d, sizeof(T), alignof(T));
        }
    }
    int size() const { return d->size; }
    bool isEmpty() const { return d->size == 0; }
    const T *constData() const {
        return reinterpret_cast<const T *>(reinterpret_cast<const char *>(d) + d->offset);
    }
};

struct QPoint { int xp, yp; QPoint() : xp(0), yp(0) {} QPoint(int x, int y) : xp(x), yp(y) {} };
struct QPointF { double xp, yp; QPointF() : xp(0), yp(0) {} QPointF(double x, double y) : xp(x), yp(y) {} };
struct QSize { int wd, ht; QSize() : wd(-1), ht(-1) {} QSize(int w, int h) : wd(w), ht(h) {} };

struct QRect {
    int x1, y1, x2, y2;
    QRect() : x1(0), y1(0), x2(-1), y2(-1) {}
    QRect(int x, int y, int w, int h) : x1(x), y1(y), x2(x + w - 1), y2(y + h - 1) {}
    int x() const { return x1; }
    int y() const { return y1; }
    int width() const { return x2 - x1 + 1; }
    int height() const { return y2 - y1 + 1; }
};

struct QRectF {
    double xp, yp, w, h;
    QRectF() : xp(0), yp(0), w(0), h(0) {}
    QRectF(double x, double y, double width, double height) : xp(x), yp(y), w(width), h(height) {}
};

struct QColor {
    int cspec;
    union {
        struct {
            uint16_t alpha;
            uint16_t red;
            uint16_t green;
            uint16_t blue;
            uint16_t pad;
        } argb;
        uint16_t array[5];
    } ct;
    QColor() : cspec(0) { std::memset(&ct, 0, sizeof(ct)); }
    QColor(const QColor &o) : cspec(o.cspec) { std::memcpy(&ct, &o.ct, sizeof(ct)); }
    QColor &operator=(const QColor &o);
    QColor(Qt::GlobalColor c);
    QColor(uint32_t rgb);
    void setNamedColor(const QString &name);
    QString name() const;
    int red() const;
    int green() const;
    int blue() const;
    int alpha() const;
    uint32_t rgba() const;
    bool isValid() const { return cspec != 0; }
};

static QColor parseColor(const std::string &s, const QColor &fallback = QColor(Qt::black)) {
    if (s.empty()) return fallback;
    QColor c;
    c.setNamedColor(QString(s));
    return c.isValid() ? c : fallback;
}

struct QMetaMethod;
struct QChildEvent;
struct QTimerEvent;

struct QMetaObject {
    struct {
        const QMetaObject *superdata;
        const void *stringdata;
        const uint32_t *data;
        const void *static_metacall;
        const void *relatedMetaObjects;
        const void *extradata;
    } d;
    enum Call { InvokeMetaMethod = 0 };
    const char *className() const;
};

struct QObjectData {
    void *vptr;
    void *q_ptr;
    void *parent;
    QList<void *> children;
    uint32_t flags;
    int postedEvents;
    QMetaObject *metaObject;
};

struct QEvent {
    void *d;
    uint16_t t;
    uint16_t flags;
    enum Type {
        Timer = 1,
        MouseButtonRelease = 3,
        User = 1000
    };
    explicit QEvent(Type type);
    virtual ~QEvent();
};
static_assert(offsetof(QEvent, t) == 16, "QEvent::t must be at offset 16");
static_assert(sizeof(QEvent) == 24, "sizeof(QEvent) must be 24");

struct QTimerEvent : public QEvent {
    int id;
    int timerId() const { return id; }
};

struct QObject {
    QObjectData *d_ptr;
    explicit QObject(QObject *parent = nullptr);
    virtual const QMetaObject *metaObject() const;
    virtual void *qt_metacast(const char *);
    virtual int qt_metacall(QMetaObject::Call, int, void **);
    virtual ~QObject();
    virtual bool event(QEvent *);
    virtual bool eventFilter(QObject *, QEvent *);
    virtual void timerEvent(QTimerEvent *);
    virtual void childEvent(QChildEvent *);
    virtual void customEvent(QEvent *);
    virtual void connectNotify(const QMetaMethod &);
    virtual void disconnectNotify(const QMetaMethod &);

    void installEventFilter(QObject *filterObj);
    int startTimer(int interval, Qt::TimerType timerType = Qt::CoarseTimer);
    void killTimer(int id);
    void moveToThread(struct QThread *targetThread);
    QThread *thread() const;
    QString objectName() const;
    bool inherits(const char *classname) const {
        const QMetaObject *mo = metaObject();
        while (mo) {
            if (std::strcmp(mo->className(), classname) == 0) return true;
            mo = mo->d.superdata;
        }
        return false;
    }
};

void qt_qFindChildren_helper(const QObject *parent, const QString &name, const QMetaObject &mo, QList<void *> *list, QFlags<Qt::FindChildOption> options);

struct QCoreApplication : public QObject {
    static QCoreApplication *instance() { return self; }
    static QCoreApplication *self;
    static void postEvent(QObject *receiver, QEvent *event, int priority = 0);
    static void processEvents(QFlags<QEventLoop::ProcessEventsFlag> flags = QEventLoop::AllEvents);
};

struct QScreen : public QObject {
    QRect geometry() const;
    QRect availableGeometry() const;
};

struct QGuiApplication : public QCoreApplication {
    static QScreen *primaryScreen();
    static Qt::ApplicationState applicationState();
};

struct QPaintDevice {
    void *vptr_paintdevice;
    uint16_t painters;
    void *reserved;
};
static_assert(sizeof(QPaintDevice) == 24, "sizeof(QPaintDevice) must be 24");

struct QImage : public QPaintDevice {
    void *d;
    enum Format { Format_Invalid = 0, Format_ARGB32 = 5, Format_ARGB32_Premultiplied = 6 };
    QImage();
    QImage(const QImage &);
    QImage &operator=(const QImage &);
    QImage(int width, int height, Format format);
    ~QImage();
    bool isNull() const;
    int width() const;
    int height() const;
    uint8_t *bits();
    const uint8_t *constBits() const;
    int bytesPerLine() const;
    void fill(const QColor &color);
    bool save(const QString &fileName, const char *format = nullptr, int quality = -1) const;
    bool save(struct QIODevice *device, const char *format = nullptr, int quality = -1) const;
    QImage convertToFormat(Format f, QFlags<Qt::ImageConversionFlag> flags = Qt::AutoColor) const;
    QImage scaled(const QSize &s, Qt::AspectRatioMode aspectMode = Qt::IgnoreAspectRatio, Qt::TransformationMode mode = Qt::FastTransformation) const;
};
static_assert(sizeof(QImage) == 32, "sizeof(QImage) must be 32");

struct QPixmap : public QPaintDevice {
    void *data;
    QPixmap(const QPixmap &);
    ~QPixmap();
    QImage toImage() const;
};
static_assert(sizeof(QPixmap) == 32, "sizeof(QPixmap) must be 32");

struct QIODevice : public QObject {
    enum OpenModeFlag { NotOpen = 0x0000, ReadOnly = 0x0001, WriteOnly = 0x0002, ReadWrite = 0x0003 };
};

struct QBuffer : public QIODevice {
    uint64_t _buf_pad[4];
    QBuffer(QByteArray *buf, QObject *parent = nullptr);
    ~QBuffer();
    bool open(QFlags<QIODevice::OpenModeFlag> openMode);
    void close();
};

struct QPen {
    void *d;
    QPen();
    QPen(const QPen &);
    QPen &operator=(const QPen &);
    QPen(Qt::PenStyle style);
    QPen(const QColor &color);
    ~QPen();
    void setColor(const QColor &color);
    void setWidthF(double width);
    void setStyle(Qt::PenStyle style);
    void setCapStyle(Qt::PenCapStyle pcs);
    void setJoinStyle(Qt::PenJoinStyle pcs);
};

struct QGradient {
    int m_type;
    int m_spread;
    void *m_stops;
    double m_data[16];
    int m_coordinateMode;
    void setColorAt(double pos, const QColor &color);
};

struct QLinearGradient : public QGradient {
    QLinearGradient(const QPointF &start, const QPointF &finalStop);
    ~QLinearGradient();
};

struct QRadialGradient : public QGradient {
    QRadialGradient(const QPointF &center, double radius);
    ~QRadialGradient();
};

struct QBrush {
    void *d;
    QBrush();
    QBrush(const QBrush &);
    QBrush &operator=(const QBrush &);
    QBrush(Qt::BrushStyle bs);
    QBrush(const QColor &color, Qt::BrushStyle bs = Qt::SolidPattern);
    QBrush(const QGradient &gradient);
    ~QBrush();
};

struct QFont {
    void *d;
    int resolve_mask;
    QFont();
    QFont(const QFont &);
    QFont &operator=(const QFont &);
    QFont(const QString &family, int pointSize = -1, int weight = -1, bool italic = false);
    ~QFont();
    void setWeight(int);
    void setItalic(bool);
    void setPixelSize(int);
};

struct QPainterPath {
    void *d;
    QPainterPath();
    ~QPainterPath();
    void moveTo(const QPointF &p);
    void lineTo(const QPointF &p);
    void cubicTo(const QPointF &ctrlPt1, const QPointF &ctrlPt2, const QPointF &endPt);
    void quadTo(const QPointF &ctrlPt, const QPointF &endPt);
    void closeSubpath();
    void setFillRule(Qt::FillRule fillRule);
};

struct QPainter {
    void *d;
    enum RenderHint { Antialiasing = 0x01, TextAntialiasing = 0x02, SmoothPixmapTransform = 0x04 };
    enum CompositionMode {
        CompositionMode_SourceOver = 0,
        CompositionMode_DestinationOver = 1,
        CompositionMode_Clear = 2,
        CompositionMode_Source = 3,
        CompositionMode_Plus = 12,
        CompositionMode_Multiply = 13,
        CompositionMode_Screen = 14,
        CompositionMode_Overlay = 15,
        CompositionMode_Darken = 16,
        CompositionMode_Lighten = 17,
        CompositionMode_HardLight = 20,
        CompositionMode_SoftLight = 21,
        CompositionMode_Difference = 22
    };
    QPainter();
    ~QPainter();
    bool begin(QPaintDevice *paintDevice);
    bool end();
    void setRenderHint(RenderHint hint, bool on = true);
    void setCompositionMode(CompositionMode mode);
    void setPen(const QPen &pen);
    void setPen(Qt::PenStyle style);
    void setBrush(const QBrush &brush);
    void setBrush(Qt::BrushStyle style);
    void setFont(const QFont &font);
    void setOpacity(double opacity);
    void fillRect(const QRectF &r, const QColor &color);
    void fillRect(const QRectF &r, const QBrush &brush);
    void drawLines(const QPointF *pointPairs, int lineCount);
    void drawRects(const QRectF *rects, int rectCount);
    void drawRoundedRect(const QRectF &rect, double xRadius, double yRadius, Qt::SizeMode mode = static_cast<Qt::SizeMode>(0));
    void drawEllipse(const QRectF &r);
    void drawPolygon(const QPointF *points, int pointCount, Qt::FillRule fillRule = Qt::OddEvenFill);
    void drawPolyline(const QPointF *points, int pointCount);
    void drawPath(const QPainterPath &path);
    void drawText(const QRectF &r, int flags, const QString &text, QRectF *br = nullptr);
    void drawImage(const QRectF &targetRect, const QImage &image, const QRectF &sourceRect, QFlags<Qt::ImageConversionFlag> flags = Qt::AutoColor);
};

struct QSvgRenderer : public QObject {
    QSvgRenderer(const QByteArray &contents, QObject *parent = nullptr);
    ~QSvgRenderer() override;
    void render(QPainter *p, const QRectF &bounds);
};

struct QWidget : public QObject, public QPaintDevice {
    void *data;
    uint64_t _pad[4];
    static QMetaObject staticMetaObject;
    QPixmap grab(const QRect &rectangle = QRect(0, 0, -1, -1));
    void setStyleSheet(const QString &styleSheet);
};

struct QAction : public QObject {
    static QMetaObject staticMetaObject;
    enum ActionEvent { Trigger = 0, Hover = 1 };
    void activate(ActionEvent event);
    QString text() const;
};

struct QToolBar : public QWidget {
    static QMetaObject staticMetaObject;
    QAction *addWidget(QWidget *widget);
};

struct QAbstractButton : public QWidget {
    void setText(const QString &text);
};

struct QToolButton : public QAbstractButton {
    explicit QToolButton(QWidget *parent = nullptr);
};

struct QApplication : public QGuiApplication {
    static QList<QWidget *> topLevelWidgets();
};

namespace QtAndroidPrivate {
jobject activity();
jobject context();
JavaVM *javaVM();
}

// ============================================================================
// Drawpile & Drawdance Binary-Compatible Declarations (ARM64 LP64 ABI)
// ============================================================================
extern "C" {
struct DP_CanvasState;
struct DP_DrawContext;
struct DP_PaintEngine;
struct DP_LayerPropsList;
struct DP_LayerProps;
struct DP_AnnotationList;
struct DP_Annotation;
struct DP_Message;
struct DP_ViewState;
struct DP_ViewModeFilter;

const char *DP_cmake_config_version();

DP_CanvasState *DP_paint_engine_view_canvas_state_inc(DP_PaintEngine *pe);
void DP_canvas_state_decref(DP_CanvasState *cs);
int DP_canvas_state_width(const DP_CanvasState *cs);
int DP_canvas_state_height(const DP_CanvasState *cs);
int DP_canvas_state_offset_x(const DP_CanvasState *cs);
int DP_canvas_state_offset_y(const DP_CanvasState *cs);
DP_LayerPropsList *DP_canvas_state_layer_props_noinc(const DP_CanvasState *cs);
DP_AnnotationList *DP_canvas_state_annotations_noinc(const DP_CanvasState *cs);

int DP_layer_props_list_count(const DP_LayerPropsList *lpl);
DP_LayerProps *DP_layer_props_list_at_noinc(const DP_LayerPropsList *lpl, int index);
int DP_layer_props_id(const DP_LayerProps *lp);
const char *DP_layer_props_title(const DP_LayerProps *lp, size_t *out_len);
uint16_t DP_layer_props_opacity(const DP_LayerProps *lp);
int DP_layer_props_blend_mode(const DP_LayerProps *lp);
bool DP_layer_props_hidden(const DP_LayerProps *lp);
bool DP_layer_props_clip(const DP_LayerProps *lp);
bool DP_layer_props_isolated(const DP_LayerProps *lp);
bool DP_layer_props_alpha_lock(const DP_LayerProps *lp);
DP_LayerPropsList *DP_layer_props_children_noinc(const DP_LayerProps *lp);

int DP_annotation_list_count(const DP_AnnotationList *al);
DP_Annotation *DP_annotation_list_at_noinc(const DP_AnnotationList *al, int index);
int DP_annotation_id(const DP_Annotation *a);
int DP_annotation_x(const DP_Annotation *a);
int DP_annotation_y(const DP_Annotation *a);
int DP_annotation_width(const DP_Annotation *a);
int DP_annotation_height(const DP_Annotation *a);
const char *DP_annotation_text(const DP_Annotation *a, size_t *out_len);
uint32_t DP_annotation_background_color(const DP_Annotation *a);

const char *DP_blend_mode_ora_name(int blend_mode);
int DP_blend_mode_by_ora_name(const char *ora_name, int not_found_value);
uint8_t DP_channel15_to_8(uint16_t c);

DP_DrawContext *DP_draw_context_new();
void DP_draw_context_free(DP_DrawContext *dc);

int DP_save_image_type_guess(const char *path);
int DP_save(DP_CanvasState *cs, DP_DrawContext *dc, int type, const char *path,
            const DP_ViewModeFilter *vmf, void *bake_fn, void *user);
}

enum DP_SaveImageType { DP_SAVE_IMAGE_UNKNOWN = 0 };
enum DP_LoadResult { DP_LOAD_RESULT_SUCCESS = 0 };
enum DP_BlendMode { DP_BLEND_MODE_NORMAL = 1 };

namespace net {
struct Message {
    DP_Message *m_data;
    Message();
    Message(const Message &o);
    ~Message();
};

struct Client : public QObject {
    static QMetaObject staticMetaObject;
    void sendCommands(int count, const Message *msgs);
    void sendMessage(const Message &msg);
};

Message makeUndoPointMessage(unsigned char contextId);
Message makeUndoMessage(unsigned char contextId, unsigned char overrideUser, bool redo);
Message makeCanvasBackgroundMessage(unsigned char contextId, const QColor &color);
Message makeCanvasResizeMessage(unsigned char contextId, int top, int right, int bottom, int left);
Message makeLayerTreeCreateMessage(unsigned char contextId, unsigned int id, unsigned int source,
                                   unsigned int target, unsigned int fill, unsigned char flags,
                                   const QString &title);
Message makeLayerAttributesMessage(unsigned char contextId, unsigned int id, unsigned char sublayer,
                                   unsigned char flags, unsigned char opacity, unsigned char blend);
Message makeLayerRetitleMessage(unsigned char contextId, unsigned int id, const QString &title);
Message makeLayerTreeDeleteMessage(unsigned char contextId, unsigned int id, unsigned int mergeTo);
Message makeLayerTreeMoveMessage(unsigned char contextId, unsigned int layer, unsigned int parent,
                                 unsigned int sibling);
Message makeFillRectMessage(unsigned char contextId, unsigned int layer, unsigned char blend,
                            unsigned int x, unsigned int y, unsigned int w, unsigned int h,
                            const QColor &color);
void makePutImageMessagesCompat(QVector<Message> &msgs, unsigned char contextId, unsigned int layerId,
                                unsigned char blendMode, int x, int y, const QImage &image, bool compat);
Message makeAnnotationCreateMessage(unsigned int contextId, unsigned short id, int x, int y,
                                    unsigned short w, unsigned short h);
Message makeAnnotationEditMessage(unsigned char contextId, unsigned short id, unsigned int bg,
                                  unsigned char flags, unsigned char border, const QString &text);
Message makeAnnotationReshapeMessage(unsigned char contextId, unsigned short id, int x, int y,
                                     unsigned short w, unsigned short h);
Message makeAnnotationDeleteMessage(unsigned char contextId, unsigned short id);
Message makeInternalPaintSyncMessage(unsigned char contextId, void (*callback)(void *), void *user);
}  // namespace net

namespace drawdance {
struct CanvasState {
    DP_CanvasState *m_data;
    CanvasState() : m_data(nullptr) {}
    explicit CanvasState(DP_CanvasState *cs) : m_data(cs) {}
    ~CanvasState();
    static CanvasState load(const QString &path, DP_LoadResult *outResult, DP_SaveImageType *outType,
                            QString *outSessionSourceParam, long long *outSessionSequenceId,
                            long long *outSessionTime, unsigned int *outContinueFlags,
                            DP_ViewState *outViewState);
    bool isNull() const { return m_data == nullptr; }
    QImage toFlatImage(bool includeBackground, bool includeSublayers, const QRect *rect,
                        const DP_ViewModeFilter *vmf, const QColor &backgroundColor) const;
    QImage layerToFlatImage(int layerId, const QRect &rect) const;
    QRect layerBounds(int layerId, bool includeSublayers) const;
};
}  // namespace drawdance

namespace canvas {
struct PaintEngine : public QObject {
    static QMetaObject staticMetaObject;
    void receiveMessages(bool local, int count, const net::Message *msgs, bool overrideAcls);
    void setLayerVisibility(int layerId, bool hidden);
    void setLayerAlphaLock(int layerId, bool alphaLock);
    bool isLayerAlphaLocked(int layerId) const;
    QColor viewBackgroundColor() const;
};

struct CanvasModel : public QObject {
    static QMetaObject staticMetaObject;
    QSize size() const;
};
}  // namespace canvas

namespace tools {
struct ToolController : public QObject {
    static QMetaObject staticMetaObject;
    void setActiveLayer(int id);
    void setForegroundColor(const QColor &color);
    void setBackgroundColor(const QColor &color);
};
}  // namespace tools

namespace widgets {
struct CanvasView : public QWidget {
    static QMetaObject staticMetaObject;
    void setZoom(double zoom);
    void zoomToFit();
    void resetZoomCenter();
    void setRotation(double angle);
    void setViewMirror(bool mirror);
    void setViewFlip(bool flip);
};
}  // namespace widgets

struct Document : public QObject {
    static QMetaObject staticMetaObject;
    void loadBlank(const QSize &size, const QColor &background, const QString &layerName,
                   const QString &trackName, bool initial);
    void loadState(const drawdance::CanvasState &canvasState, const QString &path,
                   DP_SaveImageType type, bool dirty, bool isTemplate,
                   const QString &continueSourceParam, long long continueSequenceId);
    void sendResizeCanvas(int top, int right, int bottom, int left);
    void sendCanvasBackground(const QColor &color);
    void undo();
    void redo();
    void selectAll();
    void selectNone(bool finish);
    void selectInvert();
    void selectOp(int op, const QRect &bounds, const QImage &mask);
    void clearArea();
    void fillArea(const QColor &color, DP_BlendMode mode, float opacity);
};

// ============================================================================
// Bridge State & Synchronization (Zero Shizuku)
// ============================================================================
struct McpRequest {
    std::string req_json;
    std::string resp_json;
    bool done = false;
    std::atomic<bool> cancelled{false};
    int timeout_ms = 45000;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    McpRequest() {
        pthread_mutex_init(&mu, nullptr);
        pthread_condattr_t attr;
        pthread_condattr_init(&attr);
        pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
        pthread_cond_init(&cv, &attr);
        pthread_condattr_destroy(&attr);
    }

    ~McpRequest() {
        pthread_cond_destroy(&cv);
        pthread_mutex_destroy(&mu);
    }
};

struct McpEvent : public QEvent {
    std::shared_ptr<McpRequest> req;
    explicit McpEvent(std::shared_ptr<McpRequest> r)
        : QEvent(static_cast<QEvent::Type>(QEvent::User + 201)), req(std::move(r)) {}
};

static const QEvent::Type kInitEventType = static_cast<QEvent::Type>(QEvent::User + 200);
static const QEvent::Type kMcpEventType = static_cast<QEvent::Type>(QEvent::User + 201);
static const QEvent::Type kDrainQueueEventType = static_cast<QEvent::Type>(QEvent::User + 202);

static int g_mcp_port = 9877;
static std::atomic<bool> g_fgs_active{false};
static std::atomic<bool> g_ui_ready{false};
static std::atomic<int> g_in_flight_requests{0};
static std::atomic<uint64_t> g_total_requests{0};
static std::atomic<int64_t> g_last_wakelock_ms{0};

static int64_t monotonic_ms() {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000LL + static_cast<int64_t>(ts.tv_nsec) / 1000000LL;
}

// ============================================================================
// JNI Helpers for McpForegroundService
// ============================================================================
static jobject get_android_context(JNIEnv *env) {
    jobject ctx = QtAndroidPrivate::activity();
    if (ctx) return ctx;
    ctx = QtAndroidPrivate::context();
    if (ctx) return ctx;
    if (!env) return nullptr;
    jclass appCls = env->FindClass("net/drawpile/android/McpApplication");
    if (env->ExceptionCheck()) { env->ExceptionClear(); appCls = nullptr; }
    if (appCls) {
        jmethodID m = env->GetStaticMethodID(appCls, "getAppContext", "()Landroid/content/Context;");
        if (m) {
            ctx = env->CallStaticObjectMethod(appCls, m);
            if (env->ExceptionCheck()) { env->ExceptionClear(); ctx = nullptr; }
        }
        env->DeleteLocalRef(appCls);
    }
    return ctx;
}

static jclass load_fgs_class(JNIEnv *env, jobject ctx) {
    if (!env) return nullptr;
    jclass direct = env->FindClass("net/drawpile/android/McpForegroundService");
    if (!env->ExceptionCheck() && direct) return direct;
    env->ExceptionClear();
    if (!ctx) return nullptr;

    jclass ctxCls = env->GetObjectClass(ctx);
    jobject loader = nullptr;
    jclass loaderCls = nullptr;
    jstring clsName = nullptr;
    jclass fgsCls = nullptr;
    if (ctxCls) {
        jmethodID getCl = env->GetMethodID(ctxCls, "getClassLoader", "()Ljava/lang/ClassLoader;");
        if (getCl) loader = env->CallObjectMethod(ctx, getCl);
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); goto cleanup; }
    if (loader) {
        loaderCls = env->GetObjectClass(loader);
        jmethodID loadCls = loaderCls ? env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;") : nullptr;
        clsName = env->NewStringUTF("net.drawpile.android.McpForegroundService");
        if (loadCls && clsName) fgsCls = static_cast<jclass>(env->CallObjectMethod(loader, loadCls, clsName));
    }
    if (env->ExceptionCheck()) { env->ExceptionClear(); fgsCls = nullptr; }
cleanup:
    if (clsName) env->DeleteLocalRef(clsName);
    if (loaderCls) env->DeleteLocalRef(loaderCls);
    if (loader) env->DeleteLocalRef(loader);
    if (ctxCls) env->DeleteLocalRef(ctxCls);
    return fgsCls;
}

static bool set_android_foreground_service(bool enable, int port) {
    JavaVM *vm = QtAndroidPrivate::javaVM();
    if (!vm) return false;
    JNIEnv *env = nullptr;
    bool attached = false;
    jint rc = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return false;
        attached = true;
    } else if (rc != JNI_OK || !env) {
        return false;
    }

    bool ok = false;
    jobject ctx = get_android_context(env);
    jclass fgsCls = load_fgs_class(env, ctx);
    if (fgsCls && ctx) {
        if (enable) {
            jmethodID m = env->GetStaticMethodID(fgsCls, "ensureStarted", "(Landroid/content/Context;I)V");
            if (m) {
                env->CallStaticVoidMethod(fgsCls, m, ctx, static_cast<jint>(port));
                if (!env->ExceptionCheck()) { g_fgs_active = true; ok = true; }
                else env->ExceptionClear();
            }
        } else {
            jmethodID m = env->GetStaticMethodID(fgsCls, "requestStop", "(Landroid/content/Context;)V");
            if (m) {
                env->CallStaticVoidMethod(fgsCls, m, ctx);
                if (!env->ExceptionCheck()) { g_fgs_active = false; ok = true; }
                else env->ExceptionClear();
            }
        }
    }
    if (fgsCls) env->DeleteLocalRef(fgsCls);
    if (attached) vm->DetachCurrentThread();
    return ok;
}

static bool call_fgs_bool(const char *method_name, bool pass_ctx, bool fallback) {
    JavaVM *vm = QtAndroidPrivate::javaVM();
    if (!vm) return fallback;
    JNIEnv *env = nullptr;
    bool attached = false;
    jint rc = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return fallback;
        attached = true;
    } else if (rc != JNI_OK || !env) {
        return fallback;
    }

    bool res_val = fallback;
    jobject ctx = get_android_context(env);
    jclass fgsCls = load_fgs_class(env, ctx);
    if (fgsCls && (!pass_ctx || ctx)) {
        const char *sig = pass_ctx ? "(Landroid/content/Context;)Z" : "()Z";
        jmethodID m = env->GetStaticMethodID(fgsCls, method_name, sig);
        if (m) {
            jboolean jb = pass_ctx ? env->CallStaticBooleanMethod(fgsCls, m, ctx)
                                   : env->CallStaticBooleanMethod(fgsCls, m);
            if (!env->ExceptionCheck()) res_val = (jb == JNI_TRUE);
            else env->ExceptionClear();
        }
    }
    if (fgsCls) env->DeleteLocalRef(fgsCls);
    if (attached) vm->DetachCurrentThread();
    return res_val;
}

static void touch_android_wakelock(int64_t duration_ms = 600000) {
    int64_t now = monotonic_ms();
    int64_t last = g_last_wakelock_ms.load();
    if (last > 0 && (now - last) < 60000) return;
    g_last_wakelock_ms.store(now);

    JavaVM *vm = QtAndroidPrivate::javaVM();
    if (!vm) return;
    JNIEnv *env = nullptr;
    bool attached = false;
    jint rc = vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (rc == JNI_EDETACHED) {
        if (vm->AttachCurrentThread(&env, nullptr) != JNI_OK) return;
        attached = true;
    } else if (rc != JNI_OK || !env) {
        return;
    }

    jobject ctx = get_android_context(env);
    jclass fgsCls = load_fgs_class(env, ctx);
    if (fgsCls && ctx) {
        jmethodID m = env->GetStaticMethodID(fgsCls, "touchWakeLock", "(Landroid/content/Context;J)V");
        if (m) {
            env->CallStaticVoidMethod(fgsCls, m, ctx, static_cast<jlong>(duration_ms));
            if (env->ExceptionCheck()) env->ExceptionClear();
        }
    }
    if (fgsCls) env->DeleteLocalRef(fgsCls);
    if (attached) vm->DetachCurrentThread();
}

static bool is_android_foreground_service_running() {
    bool r = call_fgs_bool("isRunning", false, g_fgs_active.load());
    g_fgs_active.store(r);
    return r;
}
static bool is_android_wakelock_held() { return call_fgs_bool("isWakeLockHeld", false, false); }
static bool is_android_screen_interactive() { return call_fgs_bool("isScreenInteractive", true, true); }
static bool is_android_device_locked() { return call_fgs_bool("isDeviceLocked", true, false); }
static bool is_android_screen_ready_for_view() { return call_fgs_bool("isScreenReadyForView", true, true); }
static bool is_android_battery_opt_ignored() { return call_fgs_bool("isBatteryOptimizationIgnored", true, true); }
static bool request_android_battery_exemption() { return call_fgs_bool("requestIgnoreBatteryOptimizations", true, false); }

// ============================================================================
// Drawpile Object Resolution & Paint-Thread Sync
// ============================================================================
static QWidget *find_main_window() {
    QList<QWidget *> widgets = QApplication::topLevelWidgets();
    for (int i = 0; i < widgets.size(); ++i) {
        QWidget *w = widgets.at(i);
        if (w && w->inherits("MainWindow")) return w;
    }
    return nullptr;
}

static Document *get_document(QWidget *mw) {
    if (!mw) return nullptr;
    QList<void *> found;
    qt_qFindChildren_helper(mw, QString(), Document::staticMetaObject, &found, Qt::FindDirectChildrenOnly);
    if (!found.isEmpty()) return static_cast<Document *>(found.at(0));
    qt_qFindChildren_helper(mw, QString(), Document::staticMetaObject, &found, Qt::FindChildrenRecursively);
    if (!found.isEmpty()) return static_cast<Document *>(found.at(0));
    return *reinterpret_cast<Document *const *>(reinterpret_cast<const char *>(mw) + 0x370);
}

static canvas::CanvasModel *get_canvas_model(Document *doc) {
    if (!doc) return nullptr;
    return *reinterpret_cast<canvas::CanvasModel *const *>(reinterpret_cast<const char *>(doc) + 0x68);
}

static tools::ToolController *get_tool_controller(Document *doc) {
    if (!doc) return nullptr;
    return *reinterpret_cast<tools::ToolController *const *>(reinterpret_cast<const char *>(doc) + 0x70);
}

static net::Client *get_client(Document *doc) {
    if (!doc) return nullptr;
    return *reinterpret_cast<net::Client *const *>(reinterpret_cast<const char *>(doc) + 0x78);
}

static uint8_t get_my_id(net::Client *cli) {
    if (!cli) return 1;
    uint8_t id = *reinterpret_cast<const uint8_t *>(reinterpret_cast<const char *>(cli) + 0x68);
    return id == 0 ? 1 : id;
}

static canvas::PaintEngine *get_paint_engine(canvas::CanvasModel *cm) {
    if (!cm) return nullptr;
    return *reinterpret_cast<canvas::PaintEngine *const *>(reinterpret_cast<const char *>(cm) + 0x48);
}

static DP_PaintEngine *get_dp_paint_engine(canvas::PaintEngine *pe) {
    if (!pe) return nullptr;
    return *reinterpret_cast<DP_PaintEngine *const *>(reinterpret_cast<const char *>(pe) + 0x58);
}

static int get_active_layer_id(tools::ToolController *tc) {
    if (!tc) return 0;
    return *reinterpret_cast<const int *>(reinterpret_cast<const char *>(tc) + 0x1648);
}

static widgets::CanvasView *find_canvas_view(QWidget *mw) {
    if (!mw) return nullptr;
    QList<void *> found;
    qt_qFindChildren_helper(mw, QString(), widgets::CanvasView::staticMetaObject, &found, Qt::FindChildrenRecursively);
    return found.isEmpty() ? nullptr : static_cast<widgets::CanvasView *>(found.at(0));
}

struct PaintSyncBarrier {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool done = false;
    PaintSyncBarrier() {
        pthread_mutex_init(&mu, nullptr);
        pthread_cond_init(&cv, nullptr);
    }
    ~PaintSyncBarrier() {
        pthread_cond_destroy(&cv);
        pthread_mutex_destroy(&mu);
    }
};

static void paint_sync_callback(void *user) {
    auto *sp = static_cast<std::shared_ptr<PaintSyncBarrier> *>(user);
    if (!sp) return;
    std::shared_ptr<PaintSyncBarrier> b = *sp;
    delete sp;
    if (!b) return;
    pthread_mutex_lock(&b->mu);
    b->done = true;
    pthread_cond_broadcast(&b->cv);
    pthread_mutex_unlock(&b->mu);
}

static void wait_paint_sync(canvas::PaintEngine *pe, int timeout_ms = 5000) {
    if (!pe) return;
    auto barrier = std::make_shared<PaintSyncBarrier>();
    auto *heap_sp = new std::shared_ptr<PaintSyncBarrier>(barrier);
    net::Message msg = net::makeInternalPaintSyncMessage(0, &paint_sync_callback, heap_sp);
    pe->receiveMessages(true, 1, &msg, false);

    int64_t deadline = monotonic_ms() + timeout_ms;
    while (true) {
        pthread_mutex_lock(&barrier->mu);
        bool done = barrier->done;
        pthread_mutex_unlock(&barrier->mu);
        if (done) break;
        if (monotonic_ms() >= deadline) {
            LOGE("wait_paint_sync timed out after %dms", timeout_ms);
            break;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents);
        usleep(5000);
    }
}

// ============================================================================
// Blend Mode & Layer Tree Helpers
// ============================================================================
static std::string blend_mode_to_str(int bm) {
    if (bm == 1) return "normal";
    const char *ora = DP_blend_mode_ora_name(bm);
    if (!ora) return "normal";
    std::string s(ora);
    if (s.rfind("svg:", 0) == 0) s = s.substr(4);
    else if (s.rfind("krita:", 0) == 0) s = s.substr(6);
    if (s == "src-over") return "normal";
    if (s == "dst-out") return "erase";
    if (s == "src-atop") return "recolor";
    if (s == "dst-over") return "behind";
    if (s == "color-burn") return "burn";
    if (s == "color-dodge") return "dodge";
    if (s == "hard-light") return "hard_light";
    if (s == "soft-light") return "soft_light";
    if (s == "plus") return "add";
    return s;
}

static int parse_blend_mode(const std::string &name, int fallback = 1) {
    if (name.empty() || name == "normal" || name == "source_over" || name == "svg:src-over") return 1;
    std::string low = name;
    for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (low == "erase" || low == "dst-out") return 0;
    if (low == "multiply") return 2;
    if (low == "divide") return 3;
    if (low == "burn" || low == "color-burn") return 4;
    if (low == "dodge" || low == "color-dodge") return 5;
    if (low == "darken") return 6;
    if (low == "lighten") return 7;
    if (low == "subtract") return 8;
    if (low == "add" || low == "plus") return 9;
    if (low == "recolor") return 10;
    if (low == "behind") return 11;
    if (low == "screen") return 13;
    if (low == "overlay") return 16;
    if (low == "hard_light" || low == "hard-light") return 17;
    if (low == "soft_light" || low == "soft-light") return 18;
    if (low == "hue") return 21;
    if (low == "saturation") return 22;
    if (low == "luminosity") return 23;
    if (low == "color") return 24;
    if (low == "difference") return 29;
    int by_ora = DP_blend_mode_by_ora_name(name.c_str(), -1);
    return by_ora >= 0 ? by_ora : fallback;
}

static QPainter::CompositionMode composition_mode_from_name(const std::string &m) {
    if (m == "clear") return QPainter::CompositionMode_Clear;
    if (m == "source") return QPainter::CompositionMode_Source;
    if (m == "plus" || m == "add") return QPainter::CompositionMode_Plus;
    if (m == "multiply") return QPainter::CompositionMode_Multiply;
    if (m == "screen") return QPainter::CompositionMode_Screen;
    if (m == "overlay") return QPainter::CompositionMode_Overlay;
    if (m == "darken") return QPainter::CompositionMode_Darken;
    if (m == "lighten") return QPainter::CompositionMode_Lighten;
    if (m == "hard_light") return QPainter::CompositionMode_HardLight;
    if (m == "soft_light") return QPainter::CompositionMode_SoftLight;
    if (m == "difference") return QPainter::CompositionMode_Difference;
    return QPainter::CompositionMode_SourceOver;
}

struct LayerEntry {
    int id = 0;
    int parent_id = 0;
    int index_in_parent = 0;
    std::string name;
    bool is_group = false;
    bool visible = true;
    uint8_t opacity = 255;
    int blend_mode = 1;
    bool clip = false;
    bool isolated = false;
    bool alpha_lock = false;
    std::vector<int> sibling_ids;
};

static void collect_layers_rec(const DP_LayerPropsList *lpl, int parent_id, std::vector<LayerEntry> &out) {
    if (!lpl) return;
    int cnt = DP_layer_props_list_count(lpl);
    std::vector<int> sibs;
    sibs.reserve(static_cast<size_t>(cnt));
    for (int i = 0; i < cnt; ++i) {
        DP_LayerProps *lp = DP_layer_props_list_at_noinc(lpl, i);
        if (lp) sibs.push_back(DP_layer_props_id(lp));
    }
    for (int i = 0; i < cnt; ++i) {
        DP_LayerProps *lp = DP_layer_props_list_at_noinc(lpl, i);
        if (!lp) continue;
        DP_LayerPropsList *ch = DP_layer_props_children_noinc(lp);
        size_t tlen = 0;
        const char *tptr = DP_layer_props_title(lp, &tlen);
        LayerEntry e;
        e.id = DP_layer_props_id(lp);
        e.parent_id = parent_id;
        e.index_in_parent = i;
        e.name = (tptr && tlen > 0) ? std::string(tptr, tlen) : std::string();
        e.is_group = (ch != nullptr);
        e.visible = !DP_layer_props_hidden(lp);
        e.opacity = DP_channel15_to_8(DP_layer_props_opacity(lp));
        e.blend_mode = DP_layer_props_blend_mode(lp);
        e.clip = DP_layer_props_clip(lp);
        e.isolated = DP_layer_props_isolated(lp);
        e.alpha_lock = DP_layer_props_alpha_lock(lp);
        e.sibling_ids = sibs;
        out.push_back(e);
        if (ch) collect_layers_rec(ch, e.id, out);
    }
}

static json::Value serialize_layer_props_list(const DP_LayerPropsList *lpl, const drawdance::CanvasState &cs) {
    json::Array arr;
    if (!lpl) return json::Value(std::move(arr));
    int cnt = DP_layer_props_list_count(lpl);
    for (int i = 0; i < cnt; ++i) {
        DP_LayerProps *lp = DP_layer_props_list_at_noinc(lpl, i);
        if (!lp) continue;
        DP_LayerPropsList *ch = DP_layer_props_children_noinc(lp);
        int lid = DP_layer_props_id(lp);
        size_t tlen = 0;
        const char *tptr = DP_layer_props_title(lp, &tlen);
        QRect b = cs.layerBounds(lid, ch != nullptr);
        json::Object obj;
        obj["id"] = json::Value(lid);
        obj["name"] = json::Value((tptr && tlen > 0) ? std::string(tptr, tlen) : std::string());
        obj["type"] = json::Value(ch ? "grouplayer" : "paintlayer");
        obj["visible"] = json::Value(!DP_layer_props_hidden(lp));
        obj["opacity"] = json::Value(static_cast<int>(DP_channel15_to_8(DP_layer_props_opacity(lp))));
        obj["blending_mode"] = json::Value(blend_mode_to_str(DP_layer_props_blend_mode(lp)));
        obj["clip"] = json::Value(DP_layer_props_clip(lp));
        obj["isolated"] = json::Value(DP_layer_props_isolated(lp));
        obj["alpha_locked"] = json::Value(DP_layer_props_alpha_lock(lp));
        obj["bounds"] = json::Object{
            {"x", json::Value(b.x())},
            {"y", json::Value(b.y())},
            {"width", json::Value(b.width())},
            {"height", json::Value(b.height())}
        };
        if (ch) {
            obj["children"] = serialize_layer_props_list(ch, cs);
        }
        arr.push_back(json::Value(std::move(obj)));
    }
    return json::Value(std::move(arr));
}

static const LayerEntry *resolve_target_layer(const std::vector<LayerEntry> &layers,
                                              tools::ToolController *tc,
                                              const json::Value &params) {
    if (params.has("layer_id")) {
        int want_id = params.get("layer_id").as_int(0);
        for (const auto &l : layers) {
            if (l.id == want_id) return &l;
        }
    }
    std::string lname = params.get("layer_name").as_string();
    if (lname.empty()) lname = params.get("name").as_string();
    if (!lname.empty()) {
        for (const auto &l : layers) {
            if (l.name == lname) return &l;
        }
        return nullptr;
    }
    int active_id = get_active_layer_id(tc);
    for (const auto &l : layers) {
        if (l.id == active_id) return &l;
    }
    for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
        if (!it->is_group) return &(*it);
    }
    return layers.empty() ? nullptr : &layers.back();
}

static uint32_t allocate_layer_id(const std::vector<LayerEntry> &layers, uint8_t ctx_id) {
    std::set<uint32_t> used;
    for (const auto &l : layers) used.insert(static_cast<uint32_t>(l.id));
    for (uint32_t elem = 1; elem <= 0xFFFF; ++elem) {
        uint32_t cand = (static_cast<uint32_t>(ctx_id) << 8) | elem;
        if (cand != 0 && used.find(cand) == used.end()) return cand;
    }
    return (static_cast<uint32_t>(ctx_id) << 8) | 0xFFFE;
}

static void ensure_parent_dir(const std::string &path) {
    size_t pos = 1;
    while ((pos = path.find('/', pos)) != std::string::npos) {
        std::string sub = path.substr(0, pos);
        mkdir(sub.c_str(), 0775);
        ++pos;
    }
}

// ============================================================================
// SVG Path & QPainter Helpers
// ============================================================================
static bool parse_svg_path_into(const std::string &d, QPainterPath &path, double ox = 0.0, double oy = 0.0) {
    size_t i = 0, n = d.size();
    auto skip_sep = [&]() {
        while (i < n && (std::isspace(static_cast<unsigned char>(d[i])) || d[i] == ',')) ++i;
    };
    auto read_num = [&](double &out) -> bool {
        skip_sep();
        if (i >= n) return false;
        const char *start = d.c_str() + i;
        char *end = nullptr;
        double v = std::strtod(start, &end);
        if (end == start) return false;
        out = v;
        i = static_cast<size_t>(end - d.c_str());
        return true;
    };

    double cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
    char cmd = 0;
    bool any = false;
    while (true) {
        skip_sep();
        if (i >= n) break;
        char ch = d[i];
        if (std::isalpha(static_cast<unsigned char>(ch))) {
            cmd = ch;
            ++i;
        } else if (!cmd) {
            break;
        }
        if (cmd == 'Z' || cmd == 'z') {
            path.closeSubpath();
            cx = sx;
            cy = sy;
            cmd = 0;
            any = true;
            continue;
        }
        bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
        char uc = static_cast<char>(std::toupper(static_cast<unsigned char>(cmd)));
        if (uc == 'M' || uc == 'L') {
            double x = 0, y = 0;
            if (!read_num(x) || !read_num(y)) break;
            if (rel) { x += cx; y += cy; }
            if (uc == 'M') {
                path.moveTo(QPointF(x - ox, y - oy));
                sx = x; sy = y;
                cmd = rel ? 'l' : 'L';
            } else {
                path.lineTo(QPointF(x - ox, y - oy));
            }
            cx = x; cy = y;
            any = true;
        } else if (uc == 'H') {
            double x = 0;
            if (!read_num(x)) break;
            if (rel) x += cx;
            path.lineTo(QPointF(x - ox, cy - oy));
            cx = x;
            any = true;
        } else if (uc == 'V') {
            double y = 0;
            if (!read_num(y)) break;
            if (rel) y += cy;
            path.lineTo(QPointF(cx - ox, y - oy));
            cy = y;
            any = true;
        } else if (uc == 'Q') {
            double x1 = 0, y1 = 0, x = 0, y = 0;
            if (!read_num(x1) || !read_num(y1) || !read_num(x) || !read_num(y)) break;
            if (rel) { x1 += cx; y1 += cy; x += cx; y += cy; }
            path.quadTo(QPointF(x1 - ox, y1 - oy), QPointF(x - ox, y - oy));
            cx = x; cy = y;
            any = true;
        } else if (uc == 'C') {
            double x1 = 0, y1 = 0, x2 = 0, y2 = 0, x = 0, y = 0;
            if (!read_num(x1) || !read_num(y1) || !read_num(x2) || !read_num(y2) || !read_num(x) || !read_num(y)) break;
            if (rel) { x1 += cx; y1 += cy; x2 += cx; y2 += cy; x += cx; y += cy; }
            path.cubicTo(QPointF(x1 - ox, y1 - oy), QPointF(x2 - ox, y2 - oy), QPointF(x - ox, y - oy));
            cx = x; cy = y;
            any = true;
        } else {
            break;
        }
    }
    return any;
}

// ============================================================================
// Pure C++ Pixel Filters (Gaussian Blur, Invert, Grayscale, Levels, Pixelize, Halftone)
// ============================================================================
static void apply_pixel_filter(QImage &img, const std::string &fname, const json::Value &cfg) {
    if (img.isNull()) return;
    int w = img.width();
    int h = img.height();
    std::string low = fname;
    for (char &c : low) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));

    uint8_t *bits = img.bits();
    int stride = img.bytesPerLine();

    if (low == "invert") {
        for (int y = 0; y < h; ++y) {
            uint8_t *row = bits + y * stride;
            for (int x = 0; x < w; ++x) {
                uint8_t a = row[x * 4 + 3];
                row[x * 4 + 0] = a > row[x * 4 + 0] ? a - row[x * 4 + 0] : 0;
                row[x * 4 + 1] = a > row[x * 4 + 1] ? a - row[x * 4 + 1] : 0;
                row[x * 4 + 2] = a > row[x * 4 + 2] ? a - row[x * 4 + 2] : 0;
            }
        }
    } else if (low == "grayscale" || low == "desaturate") {
        for (int y = 0; y < h; ++y) {
            uint8_t *row = bits + y * stride;
            for (int x = 0; x < w; ++x) {
                uint8_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                uint8_t l = static_cast<uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
                row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = l;
            }
        }
    } else if (low == "threshold") {
        int thr = cfg.get("threshold").as_int(128);
        for (int y = 0; y < h; ++y) {
            uint8_t *row = bits + y * stride;
            for (int x = 0; x < w; ++x) {
                uint8_t a = row[x * 4 + 3];
                if (a == 0) continue;
                uint8_t b = row[x * 4 + 0], g = row[x * 4 + 1], r = row[x * 4 + 2];
                int lum = ((r * 77 + g * 150 + b * 29) >> 8) * 255 / a;
                uint8_t v = (lum >= thr) ? a : 0;
                row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = v;
            }
        }
    } else if (low == "pixelize" || low == "pixelate") {
        int bsz = std::max(2, cfg.get("pixelWidth").as_int(cfg.get("size").as_int(8)));
        for (int by = 0; by < h; by += bsz) {
            for (int bx = 0; bx < w; bx += bsz) {
                int bw = std::min(bsz, w - bx), bh = std::min(bsz, h - by);
                int sum[4] = {0, 0, 0, 0};
                int cnt = bw * bh;
                for (int dy = 0; dy < bh; ++dy) {
                    uint8_t *row = bits + (by + dy) * stride;
                    for (int dx = 0; dx < bw; ++dx) {
                        for (int c = 0; c < 4; ++c) sum[c] += row[(bx + dx) * 4 + c];
                    }
                }
                uint8_t avg[4] = {
                    static_cast<uint8_t>(sum[0] / cnt), static_cast<uint8_t>(sum[1] / cnt),
                    static_cast<uint8_t>(sum[2] / cnt), static_cast<uint8_t>(sum[3] / cnt)
                };
                for (int dy = 0; dy < bh; ++dy) {
                    uint8_t *row = bits + (by + dy) * stride;
                    for (int dx = 0; dx < bw; ++dx) {
                        for (int c = 0; c < 4; ++c) row[(bx + dx) * 4 + c] = avg[c];
                    }
                }
            }
        }
    } else if (low.find("blur") != std::string::npos) {
        double rx = cfg.get("horizRadius").as_double(cfg.get("radius").as_double(2.0));
        double ry = cfg.get("vertRadius").as_double(rx);
        int kx = std::max(1, std::min(24, static_cast<int>(std::ceil(rx * 2.0))));
        int ky = std::max(1, std::min(24, static_cast<int>(std::ceil(ry * 2.0))));
        double sx = std::max(0.5, rx);
        double sy = std::max(0.5, ry);

        std::vector<double> wx(2 * kx + 1), wy(2 * ky + 1);
        double wsum = 0.0;
        for (int i = -kx; i <= kx; ++i) { wx[i + kx] = std::exp(-(i * i) / (2.0 * sx * sx)); wsum += wx[i + kx]; }
        for (double &v : wx) v /= wsum;
        wsum = 0.0;
        for (int i = -ky; i <= ky; ++i) { wy[i + ky] = std::exp(-(i * i) / (2.0 * sy * sy)); wsum += wy[i + ky]; }
        for (double &v : wy) v /= wsum;

        std::vector<float> tmp(static_cast<size_t>(w) * h * 4, 0.0f);
        for (int y = 0; y < h; ++y) {
            const uint8_t *src_row = bits + y * stride;
            float *dst_row = tmp.data() + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                double acc[4] = {0, 0, 0, 0};
                for (int k = -kx; k <= kx; ++k) {
                    int px = std::max(0, std::min(w - 1, x + k));
                    double wt = wx[k + kx];
                    for (int c = 0; c < 4; ++c) acc[c] += src_row[px * 4 + c] * wt;
                }
                for (int c = 0; c < 4; ++c) dst_row[x * 4 + c] = static_cast<float>(acc[c]);
            }
        }
        for (int y = 0; y < h; ++y) {
            uint8_t *dst_row = bits + y * stride;
            for (int x = 0; x < w; ++x) {
                double acc[4] = {0, 0, 0, 0};
                for (int k = -ky; k <= ky; ++k) {
                    int py = std::max(0, std::min(h - 1, y + k));
                    const float *src_px = tmp.data() + (static_cast<size_t>(py) * w + x) * 4;
                    double wt = wy[k + ky];
                    for (int c = 0; c < 4; ++c) acc[c] += src_px[c] * wt;
                }
                for (int c = 0; c < 4; ++c) {
                    int v = static_cast<int>(acc[c] + 0.5);
                    dst_row[x * 4 + c] = static_cast<uint8_t>(std::max(0, std::min(255, v)));
                }
            }
        }
    }
}

// ============================================================================
// DrawpilePhoneMcpBridge (Main-Thread QObject)
// ============================================================================
class DrawpileMcpBridge : public QObject {
    int timer_id_ = 0;
    bool ui_initialized_ = false;
    bool dispatching_ = false;
    QWidget *main_win_ = nullptr;
    QToolButton *btn_mcp_ = nullptr;
    std::deque<std::shared_ptr<McpRequest>> deferred_queue_;

    // Active brush state (synced with set_brush_and_colors)
    QColor fg_color_{Qt::black};
    QColor bg_color_{Qt::white};
    double brush_size_ = 6.0;
    double brush_opacity_ = 1.0;
    double brush_hardness_ = 0.85;
    double brush_spacing_ = 0.15;
    std::string brush_blend_ = "normal";
    bool eraser_mode_ = false;

    void setup_mcp_button(QWidget *mw) {
        if (btn_mcp_ || !mw) return;
        QList<void *> tbs;
        qt_qFindChildren_helper(mw, QString(), QToolBar::staticMetaObject, &tbs, Qt::FindChildrenRecursively);
        if (tbs.isEmpty()) return;
        QToolBar *tb = static_cast<QToolBar *>(tbs.at(0));
        if (!tb) return;
        btn_mcp_ = new QToolButton(tb);
        btn_mcp_->setText(QString("MCP:9877"));
        btn_mcp_->setStyleSheet(QString(
            "QToolButton { background: #1f4d36; color: #d1fae5; border: 1px solid #34d399; border-radius: 5px; padding: 4px 8px; font-size: 11px; }"
        ));
        btn_mcp_->installEventFilter(this);
        tb->addWidget(btn_mcp_);
    }

    void try_init_ui() {
        if (ui_initialized_) return;
        QWidget *mw = find_main_window();
        if (!mw) return;
        main_win_ = mw;
        ui_initialized_ = true;
        g_ui_ready.store(true);
        if (timer_id_) {
            killTimer(timer_id_);
            timer_id_ = 0;
        }
        setup_mcp_button(mw);
        set_android_foreground_service(true, g_mcp_port);
        LOGI("Drawpile MCP Bridge UI ready (MainWindow=%p, port=%d)", mw, g_mcp_port);
    }

    static void send_cmds_and_sync(net::Client *cli, canvas::PaintEngine *pe,
                                   const std::vector<net::Message> &msgs, bool defer_sync) {
        if (msgs.empty() || !cli) return;
        cli->sendCommands(static_cast<int>(msgs.size()), msgs.data());
        if (!defer_sync && pe) wait_paint_sync(pe);
    }

    static void commit_qimage_to_layer(net::Client *cli, canvas::PaintEngine *pe, uint8_t ctx_id,
                                       uint32_t layer_id, uint8_t blend_mode, int x, int y,
                                       const QImage &img, bool defer_sync) {
        if (!cli || img.isNull()) return;
        QImage argb = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
        QVector<net::Message> put_msgs;
        net::makePutImageMessagesCompat(put_msgs, ctx_id, layer_id, blend_mode, x, y, argb, false);
        std::vector<net::Message> batch;
        batch.reserve(static_cast<size_t>(put_msgs.size()) + 1);
        batch.push_back(net::makeUndoPointMessage(ctx_id));
        const net::Message *arr = put_msgs.constData();
        for (int i = 0; i < put_msgs.size(); ++i) batch.push_back(arr[i]);
        cli->sendCommands(static_cast<int>(batch.size()), batch.data());
        if (!defer_sync && pe) wait_paint_sync(pe);
    }

    std::string dispatch_command(const std::string &raw, bool defer_refresh = false) {
        json::Value req;
        if (!json::parse(raw, req) || !req.is_object()) {
            return json::dump(json::Object{
                {"status", json::Value("error")},
                {"error", json::Value("Invalid JSON request")}
            });
        }
        std::string cmd = req.get("command").as_string();
        if (cmd.empty()) cmd = req.get("type").as_string();
        const json::Value &params = req.has("params") ? req.get("params") : req;

        QWidget *mw = find_main_window();
        if (!mw) {
            return json::dump(json::Object{
                {"status", json::Value("error")},
                {"error", json::Value("Drawpile MainWindow not initialized yet")}
            });
        }
        Document *doc = get_document(mw);
        canvas::CanvasModel *cm = get_canvas_model(doc);
        canvas::PaintEngine *pe = get_paint_engine(cm);
        DP_PaintEngine *dpe = get_dp_paint_engine(pe);
        tools::ToolController *tc = get_tool_controller(doc);
        net::Client *cli = get_client(doc);
        uint8_t ctx_id = get_my_id(cli);

        json::Object result;
        try {
            if (cmd == "ping" || cmd == "get_drawpile_info") {
                bool fgs_live = is_android_foreground_service_running();
                result["drawpile_version"] = json::Value(DP_cmake_config_version() ? DP_cmake_config_version() : "2.3.1");
                result["ui_ready"] = json::Value(ui_initialized_);
                result["mcp_port"] = json::Value(g_mcp_port);
                result["foreground_service_active"] = json::Value(fgs_live);
                result["wake_lock_held"] = json::Value(is_android_wakelock_held());
                result["battery_optimization_ignored"] = json::Value(is_android_battery_opt_ignored());
                result["screen_interactive"] = json::Value(is_android_screen_interactive());
                result["device_locked"] = json::Value(is_android_device_locked());
                Qt::ApplicationState app_st = QGuiApplication::applicationState();
                const char *st_name = (app_st == Qt::ApplicationActive) ? "active"
                    : (app_st == Qt::ApplicationInactive) ? "inactive"
                    : (app_st == Qt::ApplicationHidden) ? "hidden" : "suspended";
                result["app_state"] = json::Value(st_name);
                result["in_flight_requests"] = json::Value(g_in_flight_requests.load());
                result["total_requests"] = json::Value(static_cast<double>(g_total_requests.load()));
                if (QScreen *scr = QGuiApplication::primaryScreen()) {
                    QRect sg = scr->geometry();
                    QRect ag = scr->availableGeometry();
                    result["screen"] = json::Object{
                        {"width", json::Value(sg.width())},
                        {"height", json::Value(sg.height())},
                        {"available_width", json::Value(ag.width())},
                        {"available_height", json::Value(ag.height())},
                        {"orientation", json::Value(ag.height() >= ag.width() ? "portrait" : "landscape")}
                    };
                }
                if (dpe) {
                    DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                    if (raw_cs) {
                        drawdance::CanvasState cs(raw_cs);
                        std::vector<LayerEntry> layers;
                        collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                        result["active_document"] = json::Object{
                            {"width", json::Value(DP_canvas_state_width(raw_cs))},
                            {"height", json::Value(DP_canvas_state_height(raw_cs))},
                            {"layer_count", json::Value(static_cast<int>(layers.size()))},
                            {"active_layer_id", json::Value(get_active_layer_id(tc))}
                        };
                    }
                }
                result["brush"] = json::Object{
                    {"foreground_color", json::Value(fg_color_.name().toStd())},
                    {"background_color", json::Value(bg_color_.name().toStd())},
                    {"brush_size", json::Value(brush_size_)},
                    {"opacity", json::Value(brush_opacity_)},
                    {"hardness", json::Value(brush_hardness_)},
                    {"spacing", json::Value(brush_spacing_)},
                    {"blending_mode", json::Value(brush_blend_)},
                    {"eraser_mode", json::Value(eraser_mode_)}
                };
            } else if (cmd == "get_document_info") {
                if (!dpe) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                result["width"] = json::Value(DP_canvas_state_width(raw_cs));
                result["height"] = json::Value(DP_canvas_state_height(raw_cs));
                result["offset_x"] = json::Value(DP_canvas_state_offset_x(raw_cs));
                result["offset_y"] = json::Value(DP_canvas_state_offset_y(raw_cs));
                result["background_color"] = json::Value(pe->viewBackgroundColor().name().toStd());
                int act_id = get_active_layer_id(tc);
                result["active_layer_id"] = json::Value(act_id);
                std::vector<LayerEntry> flat;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, flat);
                for (const auto &l : flat) {
                    if (l.id == act_id) { result["active_layer"] = json::Value(l.name); break; }
                }
                result["layers"] = serialize_layer_props_list(DP_canvas_state_layer_props_noinc(raw_cs), cs);
                json::Array ann_arr;
                DP_AnnotationList *al = DP_canvas_state_annotations_noinc(raw_cs);
                if (al) {
                    int ac = DP_annotation_list_count(al);
                    for (int i = 0; i < ac; ++i) {
                        DP_Annotation *a = DP_annotation_list_at_noinc(al, i);
                        if (!a) continue;
                        size_t tlen = 0;
                        const char *tptr = DP_annotation_text(a, &tlen);
                        ann_arr.push_back(json::Object{
                            {"id", json::Value(DP_annotation_id(a))},
                            {"x", json::Value(DP_annotation_x(a))},
                            {"y", json::Value(DP_annotation_y(a))},
                            {"width", json::Value(DP_annotation_width(a))},
                            {"height", json::Value(DP_annotation_height(a))},
                            {"text", json::Value((tptr && tlen > 0) ? std::string(tptr, tlen) : std::string())}
                        });
                    }
                }
                result["annotations"] = json::Value(std::move(ann_arr));
            } else if (cmd == "get_layer_info") {
                if (!dpe) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (!tgt) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Layer not found")}});
                QRect b = cs.layerBounds(tgt->id, tgt->is_group);
                result["layer"] = json::Object{
                    {"id", json::Value(tgt->id)},
                    {"name", json::Value(tgt->name)},
                    {"type", json::Value(tgt->is_group ? "grouplayer" : "paintlayer")},
                    {"visible", json::Value(tgt->visible)},
                    {"opacity", json::Value(static_cast<int>(tgt->opacity))},
                    {"blending_mode", json::Value(blend_mode_to_str(tgt->blend_mode))},
                    {"clip", json::Value(tgt->clip)},
                    {"isolated", json::Value(tgt->isolated)},
                    {"alpha_locked", json::Value(tgt->alpha_lock)},
                    {"bounds", json::Object{
                        {"x", json::Value(b.x())}, {"y", json::Value(b.y())},
                        {"width", json::Value(b.width())}, {"height", json::Value(b.height())}
                    }}
                };
            } else if (cmd == "create_document") {
                if (!doc) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Document object is null")}});
                int w = std::max(1, params.get("width").as_int(1080));
                int h = std::max(1, params.get("height").as_int(1920));
                QColor bg = parseColor(params.get("background_color").as_string("#ffffff"), QColor(Qt::white));
                std::string lname = params.get("layer_name").as_string("Layer 1");
                doc->loadBlank(QSize(w, h), bg, QString(lname), QString("Track 1"), false);
                cm = get_canvas_model(doc);
                pe = get_paint_engine(cm);
                if (pe) wait_paint_sync(pe);
                result["width"] = json::Value(w);
                result["height"] = json::Value(h);
                result["background_color"] = json::Value(bg.name().toStd());
            } else if (cmd == "open_document") {
                if (!doc) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Document object is null")}});
                std::string path = params.get("file_path").as_string();
                if (path.empty()) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Missing file_path")}});
                DP_LoadResult lr = DP_LOAD_RESULT_SUCCESS;
                DP_SaveImageType st = DP_SAVE_IMAGE_UNKNOWN;
                QString srcParam;
                long long seqId = 0, stime = 0;
                unsigned int cflags = 0;
                drawdance::CanvasState cs = drawdance::CanvasState::load(QString(path), &lr, &st, &srcParam, &seqId, &stime, &cflags, nullptr);
                if (lr != 0 || cs.isNull()) {
                    return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Failed to load file (code=" + std::to_string(lr) + ")")}});
                }
                doc->loadState(cs, QString(path), st, false, false, srcParam, seqId);
                cm = get_canvas_model(doc);
                pe = get_paint_engine(cm);
                if (pe) wait_paint_sync(pe);
                result["opened"] = json::Value(true);
                result["file_path"] = json::Value(path);
                result["width"] = json::Value(DP_canvas_state_width(cs.m_data));
                result["height"] = json::Value(DP_canvas_state_height(cs.m_data));
            } else if (cmd == "save_document" || cmd == "export_image") {
                if (!dpe) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                std::string path = params.get("file_path").as_string();
                if (path.empty()) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Missing file_path")}});
                ensure_parent_dir(path);
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                int save_type = DP_save_image_type_guess(path.c_str());
                bool ok = false;
                if (save_type != 0) {
                    DP_DrawContext *dc = DP_draw_context_new();
                    int rc = DP_save(raw_cs, dc, save_type, path.c_str(), nullptr, nullptr, nullptr);
                    DP_draw_context_free(dc);
                    ok = (rc == 0);
                }
                if (!ok) {
                    QImage flat = cs.toFlatImage(true, true, nullptr, nullptr, QColor());
                    ok = flat.save(QString(path));
                }
                result["saved"] = json::Value(ok);
                result["file_path"] = json::Value(path);
            } else if (cmd == "create_layer") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);

                std::string lname = params.get("name").as_string("Layer");
                std::string ltype = params.get("type").as_string("paintlayer");
                bool is_group = (ltype == "grouplayer" || ltype == "group");
                uint32_t new_id = allocate_layer_id(layers, ctx_id);

                uint32_t target_id = 0;
                uint8_t create_flags = is_group ? 0x01 : 0x00;
                std::string pname = params.get("parent_name").as_string();
                std::string aname = params.get("above_layer").as_string();
                if (!aname.empty()) {
                    for (const auto &l : layers) {
                        if (l.name == aname) { target_id = static_cast<uint32_t>(l.id); break; }
                    }
                } else if (!pname.empty()) {
                    for (const auto &l : layers) {
                        if (l.name == pname) {
                            target_id = static_cast<uint32_t>(l.id);
                            create_flags |= 0x02; // into group
                            break;
                        }
                    }
                }

                uint8_t op = static_cast<uint8_t>(std::max(0, std::min(255, params.get("opacity").as_int(255))));
                int bm = parse_blend_mode(params.get("blending_mode").as_string("normal"), 1);
                bool vis = params.get("visible").as_bool(true);
                bool clip = params.get("clip").as_bool(false);
                bool isolated = params.get("isolated").as_bool(false);

                std::vector<net::Message> msgs;
                msgs.push_back(net::makeUndoPointMessage(ctx_id));
                msgs.push_back(net::makeLayerTreeCreateMessage(ctx_id, new_id, 0, target_id, 0, create_flags, QString(lname)));
                if (op != 255 || bm != 1 || clip || isolated) {
                    uint8_t aflags = (isolated ? 0x04 : 0) | (clip ? 0x08 : 0);
                    msgs.push_back(net::makeLayerAttributesMessage(ctx_id, new_id, 0, aflags, op, static_cast<uint8_t>(bm)));
                }
                send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                if (!vis) pe->setLayerVisibility(static_cast<int>(new_id), true);
                if (tc) tc->setActiveLayer(static_cast<int>(new_id));
                result["layer"] = json::Object{
                    {"id", json::Value(new_id)},
                    {"name", json::Value(lname)},
                    {"type", json::Value(is_group ? "grouplayer" : "paintlayer")},
                    {"visible", json::Value(vis)},
                    {"opacity", json::Value(static_cast<int>(op))},
                    {"blending_mode", json::Value(blend_mode_to_str(bm))}
                };
            } else if (cmd == "modify_layer") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (!tgt) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Layer not found")}});

                std::string op = params.get("operation").as_string("update");
                std::vector<net::Message> msgs;
                if (op == "delete" || op == "remove") {
                    msgs.push_back(net::makeUndoPointMessage(ctx_id));
                    msgs.push_back(net::makeLayerTreeDeleteMessage(ctx_id, static_cast<uint32_t>(tgt->id), 0));
                    send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                    result["removed"] = json::Value(true);
                } else if (op == "duplicate") {
                    uint32_t new_id = allocate_layer_id(layers, ctx_id);
                    std::string new_name = params.get("new_name").as_string(tgt->name + " Copy");
                    msgs.push_back(net::makeUndoPointMessage(ctx_id));
                    msgs.push_back(net::makeLayerTreeCreateMessage(
                        ctx_id, new_id, static_cast<uint32_t>(tgt->id), static_cast<uint32_t>(tgt->id), 0, 0, QString(new_name)));
                    send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                    if (tc) tc->setActiveLayer(static_cast<int>(new_id));
                    result["layer"] = json::Object{{"id", json::Value(new_id)}, {"name", json::Value(new_name)}};
                } else if (op == "merge_down") {
                    uint32_t merge_to = 0;
                    if (tgt->index_in_parent > 0) {
                        merge_to = static_cast<uint32_t>(tgt->sibling_ids[static_cast<size_t>(tgt->index_in_parent - 1)]);
                    }
                    if (merge_to == 0) {
                        return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No layer below to merge down into")}});
                    }
                    msgs.push_back(net::makeUndoPointMessage(ctx_id));
                    msgs.push_back(net::makeLayerTreeDeleteMessage(ctx_id, static_cast<uint32_t>(tgt->id), merge_to));
                    send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                    result["merged_into"] = json::Value(merge_to);
                } else {
                    bool need_undo = false;
                    if (params.has("new_name")) {
                        if (!need_undo) { msgs.push_back(net::makeUndoPointMessage(ctx_id)); need_undo = true; }
                        msgs.push_back(net::makeLayerRetitleMessage(ctx_id, static_cast<uint32_t>(tgt->id), QString(params.get("new_name").as_string())));
                    }
                    if (params.has("opacity") || params.has("blending_mode") || params.has("clip") || params.has("isolated")) {
                        if (!need_undo) { msgs.push_back(net::makeUndoPointMessage(ctx_id)); need_undo = true; }
                        uint8_t new_op = static_cast<uint8_t>(std::max(0, std::min(255, params.get("opacity").as_int(tgt->opacity))));
                        int new_bm = params.has("blending_mode")
                            ? parse_blend_mode(params.get("blending_mode").as_string(), tgt->blend_mode)
                            : tgt->blend_mode;
                        bool new_clip = params.get("clip").as_bool(tgt->clip);
                        bool new_iso = params.get("isolated").as_bool(tgt->isolated);
                        uint8_t aflags = (new_iso ? 0x04 : 0) | (new_clip ? 0x08 : 0);
                        msgs.push_back(net::makeLayerAttributesMessage(ctx_id, static_cast<uint32_t>(tgt->id), 0, aflags, new_op, static_cast<uint8_t>(new_bm)));
                    }
                    if (!msgs.empty()) send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                    if (params.has("visible")) pe->setLayerVisibility(tgt->id, !params.get("visible").as_bool(true));
                    if (params.has("alpha_locked")) pe->setLayerAlphaLock(tgt->id, params.get("alpha_locked").as_bool(false));
                    if (params.get("set_active").as_bool(false) && tc) tc->setActiveLayer(tgt->id);
                    result["updated"] = json::Value(true);
                    result["id"] = json::Value(tgt->id);
                }
            } else if (cmd == "set_brush_and_colors") {
                if (params.has("foreground_color")) {
                    fg_color_ = parseColor(params.get("foreground_color").as_string(), fg_color_);
                    if (tc) tc->setForegroundColor(fg_color_);
                }
                if (params.has("background_color")) {
                    bg_color_ = parseColor(params.get("background_color").as_string(), bg_color_);
                    if (tc) tc->setBackgroundColor(bg_color_);
                }
                if (params.has("brush_size")) brush_size_ = std::max(0.5, params.get("brush_size").as_double(brush_size_));
                if (params.has("opacity")) brush_opacity_ = std::max(0.0, std::min(1.0, params.get("opacity").as_double(brush_opacity_)));
                if (params.has("hardness")) brush_hardness_ = std::max(0.0, std::min(1.0, params.get("hardness").as_double(brush_hardness_)));
                if (params.has("spacing")) brush_spacing_ = std::max(0.02, std::min(2.0, params.get("spacing").as_double(brush_spacing_)));
                if (params.has("blending_mode")) brush_blend_ = params.get("blending_mode").as_string("normal");
                if (params.has("eraser_mode")) eraser_mode_ = params.get("eraser_mode").as_bool(false);
                result["foreground_color"] = json::Value(fg_color_.name().toStd());
                result["background_color"] = json::Value(bg_color_.name().toStd());
                result["brush_size"] = json::Value(brush_size_);
                result["opacity"] = json::Value(brush_opacity_);
                result["hardness"] = json::Value(brush_hardness_);
                result["eraser_mode"] = json::Value(eraser_mode_);
            } else if (cmd == "paint_strokes") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                int cw = DP_canvas_state_width(raw_cs), ch = DP_canvas_state_height(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                DP_canvas_state_decref(raw_cs);

                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (!tgt || tgt->is_group) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Target paint layer not found")}});

                const json::Value &strokes = params.get("strokes");
                if (!strokes.is_array() || strokes.a.empty()) {
                    result["painted_count"] = json::Value(0);
                } else {
                    double bsize = params.get("brush_size").as_double(brush_size_);
                    double bop = params.get("opacity").as_double(brush_opacity_);
                    bool is_erase = params.get("eraser_mode").as_bool(eraser_mode_);
                    std::string scol_str = params.get("color").as_string();
                    QColor scol = scol_str.empty()
                        ? (params.get("stroke_style").as_string() == "BackgroundColor" ? bg_color_ : fg_color_)
                        : parseColor(scol_str, fg_color_);

                    // Compute tight bounding box across all strokes
                    double minx = cw, miny = ch, maxx = 0, maxy = 0;
                    auto expand_pt = [&](double px, double py, double pad) {
                        minx = std::min(minx, px - pad);
                        miny = std::min(miny, py - pad);
                        maxx = std::max(maxx, px + pad);
                        maxy = std::max(maxy, py + pad);
                    };
                    double pad = bsize + 8.0;
                    for (const auto &st : strokes.a) {
                        std::string kind = st.get("kind").as_string("line");
                        if (kind == "line") {
                            expand_pt(st.get("x1").as_double(), st.get("y1").as_double(), pad);
                            expand_pt(st.get("x2").as_double(), st.get("y2").as_double(), pad);
                        } else if (kind == "rect" || kind == "ellipse") {
                            double rx = st.get("x").as_double(), ry = st.get("y").as_double();
                            double rw = st.get("width").as_double(), rh = st.get("height").as_double();
                            expand_pt(rx, ry, pad);
                            expand_pt(rx + rw, ry + rh, pad);
                        } else if ((kind == "polygon" || kind == "path") && st.get("points").is_array()) {
                            for (const auto &pt : st.get("points").a) {
                                expand_pt(pt.get("x").as_double(), pt.get("y").as_double(), pad);
                            }
                        }
                    }
                    int rx = std::max(0, static_cast<int>(std::floor(minx)));
                    int ry = std::max(0, static_cast<int>(std::floor(miny)));
                    int rx1 = std::min(cw, static_cast<int>(std::ceil(maxx)));
                    int ry1 = std::min(ch, static_cast<int>(std::ceil(maxy)));
                    int rw = rx1 - rx, rh = ry1 - ry;
                    if (rw <= 0 || rh <= 0) {
                        result["painted_count"] = json::Value(0);
                    } else {
                        QImage img(rw, rh, QImage::Format_ARGB32_Premultiplied);
                        img.fill(QColor(Qt::transparent));
                        QPainter painter;
                        painter.begin(&img);
                        painter.setRenderHint(QPainter::Antialiasing, true);
                        painter.setOpacity(bop);
                        QColor draw_col = is_erase ? QColor(Qt::black) : scol;

                        int count = 0;
                        for (const auto &st : strokes.a) {
                            std::string kind = st.get("kind").as_string("line");
                            double st_size = st.get("brush_size").as_double(bsize);
                            QPen pen(draw_col);
                            pen.setCapStyle(Qt::RoundCap);
                            pen.setJoinStyle(Qt::RoundJoin);

                            if (kind == "line") {
                                double x1 = st.get("x1").as_double() - rx, y1 = st.get("y1").as_double() - ry;
                                double x2 = st.get("x2").as_double() - rx, y2 = st.get("y2").as_double() - ry;
                                double p1 = st.get("pressure1").as_double(1.0);
                                double p2 = st.get("pressure2").as_double(1.0);
                                if (std::fabs(p1 - p2) < 0.05) {
                                    pen.setWidthF(std::max(0.5, st_size * (p1 + p2) * 0.5));
                                    painter.setPen(pen);
                                    QPointF pair[2] = {QPointF(x1, y1), QPointF(x2, y2)};
                                    painter.drawLines(pair, 1);
                                } else {
                                    int steps = std::max(4, static_cast<int>(std::hypot(x2 - x1, y2 - y1) / 2.0));
                                    for (int i = 0; i < steps; ++i) {
                                        double t0 = static_cast<double>(i) / steps;
                                        double t1 = static_cast<double>(i + 1) / steps;
                                        double pr = p1 + (p2 - p1) * ((t0 + t1) * 0.5);
                                        pen.setWidthF(std::max(0.5, st_size * pr));
                                        painter.setPen(pen);
                                        QPointF seg[2] = {
                                            QPointF(x1 + (x2 - x1) * t0, y1 + (y2 - y1) * t0),
                                            QPointF(x1 + (x2 - x1) * t1, y1 + (y2 - y1) * t1)
                                        };
                                        painter.drawLines(seg, 1);
                                    }
                                }
                                ++count;
                            } else if (kind == "rect") {
                                pen.setWidthF(st_size);
                                painter.setPen(pen);
                                painter.setBrush(Qt::NoBrush);
                                QRectF r(st.get("x").as_double() - rx, st.get("y").as_double() - ry,
                                         st.get("width").as_double(), st.get("height").as_double());
                                painter.drawRects(&r, 1);
                                ++count;
                            } else if (kind == "ellipse") {
                                pen.setWidthF(st_size);
                                painter.setPen(pen);
                                painter.setBrush(Qt::NoBrush);
                                QRectF r(st.get("x").as_double() - rx, st.get("y").as_double() - ry,
                                         st.get("width").as_double(), st.get("height").as_double());
                                painter.drawEllipse(r);
                                ++count;
                            } else if ((kind == "polygon" || kind == "path") && st.get("points").is_array()) {
                                const auto &parr = st.get("points").a;
                                bool has_pressure = false;
                                for (const auto &pt : parr) {
                                    if (pt.has("pressure")) { has_pressure = true; break; }
                                }
                                if (parr.size() >= 2 && has_pressure) {
                                    for (size_t i = 0; i + 1 < parr.size(); ++i) {
                                        double p0 = parr[i].get("pressure").as_double(1.0);
                                        double p1 = parr[i + 1].get("pressure").as_double(1.0);
                                        pen.setWidthF(std::max(0.5, st_size * (p0 + p1) * 0.5));
                                        painter.setPen(pen);
                                        QPointF seg[2] = {
                                            QPointF(parr[i].get("x").as_double() - rx, parr[i].get("y").as_double() - ry),
                                            QPointF(parr[i + 1].get("x").as_double() - rx, parr[i + 1].get("y").as_double() - ry)
                                        };
                                        painter.drawLines(seg, 1);
                                    }
                                } else if (!parr.empty()) {
                                    pen.setWidthF(st_size);
                                    painter.setPen(pen);
                                    painter.setBrush(Qt::NoBrush);
                                    std::vector<QPointF> pts;
                                    pts.reserve(parr.size());
                                    for (const auto &pt : parr) {
                                        pts.emplace_back(pt.get("x").as_double() - rx, pt.get("y").as_double() - ry);
                                    }
                                    if (kind == "polygon" || st.get("closed").as_bool(false)) {
                                        painter.drawPolygon(pts.data(), static_cast<int>(pts.size()));
                                    } else {
                                        painter.drawPolyline(pts.data(), static_cast<int>(pts.size()));
                                    }
                                }
                                ++count;
                            }
                        }
                        painter.end();
                        uint8_t bm = is_erase ? 0 : static_cast<uint8_t>(parse_blend_mode(brush_blend_, 1));
                        commit_qimage_to_layer(cli, pe, ctx_id, static_cast<uint32_t>(tgt->id), bm, rx, ry, img, defer_refresh);
                        result["painted_count"] = json::Value(count);
                    }
                }
            } else if (cmd == "draw_shapes") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                int cw = DP_canvas_state_width(raw_cs), ch = DP_canvas_state_height(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (!tgt || tgt->is_group) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Target paint layer not found")}});

                int rx = std::max(0, params.get("region_x").as_int(0));
                int ry = std::max(0, params.get("region_y").as_int(0));
                int rw = std::min(cw - rx, params.get("region_width").as_int(cw - rx));
                int rh = std::min(ch - ry, params.get("region_height").as_int(ch - ry));
                if (rw <= 0 || rh <= 0) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Invalid region dimensions")}});

                const json::Value &shapes = params.get("shapes");
                bool needs_existing = false;
                if (shapes.is_array()) {
                    for (const auto &sh : shapes.a) {
                        std::string bm = sh.get("blend_mode").as_string("source_over");
                        if (!bm.empty() && bm != "source_over") { needs_existing = true; break; }
                    }
                }

                QImage img;
                if (needs_existing) {
                    img = cs.layerToFlatImage(tgt->id, QRect(rx, ry, rw, rh));
                    if (img.isNull()) img = QImage(rw, rh, QImage::Format_ARGB32_Premultiplied);
                    else img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                } else {
                    img = QImage(rw, rh, QImage::Format_ARGB32_Premultiplied);
                    img.fill(QColor(Qt::transparent));
                }

                QPainter painter;
                if (!painter.begin(&img)) {
                    return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("QPainter::begin failed")}});
                }
                painter.setRenderHint(QPainter::Antialiasing, true);
                painter.setRenderHint(QPainter::TextAntialiasing, true);

                int drawn = 0;
                if (shapes.is_array()) {
                    for (const auto &sh : shapes.a) {
                        std::string kind = sh.get("kind").as_string();
                        if (kind.empty()) kind = sh.get("type").as_string("rect");
                        painter.setOpacity(sh.get("opacity").as_double(1.0));
                        painter.setCompositionMode(composition_mode_from_name(sh.get("blend_mode").as_string("source_over")));

                        std::string stroke_str = sh.has("stroke_color") ? sh.get("stroke_color").as_string() : sh.get("stroke").as_string();
                        std::string fill_str = sh.has("fill_color") ? sh.get("fill_color").as_string() : sh.get("fill").as_string();

                        if (!stroke_str.empty()) {
                            QPen pen(parseColor(stroke_str));
                            pen.setWidthF(sh.get("stroke_width").as_double(2.0));
                            pen.setCapStyle(Qt::RoundCap);
                            pen.setJoinStyle(Qt::RoundJoin);
                            painter.setPen(pen);
                        } else {
                            painter.setPen(Qt::NoPen);
                        }

                        if (sh.has("gradient") && sh.get("gradient").is_object()) {
                            const auto &g = sh.get("gradient");
                            std::string gtype = g.get("type").as_string("linear");
                            const auto &stops = g.get("stops");
                            if (gtype == "radial") {
                                QRadialGradient rg(QPointF(g.get("cx").as_double(rw / 2.0) - rx, g.get("cy").as_double(rh / 2.0) - ry),
                                                   g.get("radius").as_double(std::min(rw, rh) / 2.0));
                                if (stops.is_array()) {
                                    for (const auto &st : stops.a) rg.setColorAt(st.get("pos").as_double(0.0), parseColor(st.get("color").as_string("#000000")));
                                }
                                painter.setBrush(QBrush(rg));
                            } else {
                                QLinearGradient lg(QPointF(g.get("x1").as_double(0) - rx, g.get("y1").as_double(0) - ry),
                                                   QPointF(g.get("x2").as_double(rw) - rx, g.get("y2").as_double(rh) - ry));
                                if (stops.is_array()) {
                                    for (const auto &st : stops.a) lg.setColorAt(st.get("pos").as_double(0.0), parseColor(st.get("color").as_string("#000000")));
                                }
                                painter.setBrush(QBrush(lg));
                            }
                        } else if (!fill_str.empty()) {
                            painter.setBrush(QBrush(parseColor(fill_str)));
                        } else {
                            painter.setBrush(Qt::NoBrush);
                        }

                        if (kind == "fill") {
                            QRectF full(0, 0, rw, rh);
                            if (sh.has("gradient")) painter.drawRects(&full, 1);
                            else painter.fillRect(full, parseColor(fill_str.empty() ? "#ffffff" : fill_str));
                            ++drawn;
                        } else if (kind == "rect") {
                            QRectF r(sh.get("x").as_double() - rx, sh.get("y").as_double() - ry, sh.get("width").as_double(), sh.get("height").as_double());
                            double rad = sh.get("radius").as_double(0.0);
                            if (rad > 0.0) painter.drawRoundedRect(r, rad, rad);
                            else painter.drawRects(&r, 1);
                            ++drawn;
                        } else if (kind == "ellipse" || kind == "circle") {
                            QRectF r(sh.get("x").as_double() - rx, sh.get("y").as_double() - ry, sh.get("width").as_double(), sh.get("height").as_double());
                            painter.drawEllipse(r);
                            ++drawn;
                        } else if (kind == "line") {
                            if (stroke_str.empty()) {
                                QPen pen(parseColor(sh.get("color").as_string("#000000")));
                                pen.setWidthF(sh.get("stroke_width").as_double(2.0));
                                pen.setCapStyle(Qt::RoundCap);
                                painter.setPen(pen);
                            }
                            QPointF pair[2] = {
                                QPointF(sh.get("x1").as_double() - rx, sh.get("y1").as_double() - ry),
                                QPointF(sh.get("x2").as_double() - rx, sh.get("y2").as_double() - ry)
                            };
                            painter.drawLines(pair, 1);
                            ++drawn;
                        } else if ((kind == "polygon" || kind == "polyline") && sh.get("points").is_array()) {
                            std::vector<QPointF> pts;
                            for (const auto &pt : sh.get("points").a) {
                                pts.emplace_back(pt.get("x").as_double() - rx, pt.get("y").as_double() - ry);
                            }
                            if (!pts.empty()) {
                                if (kind == "polygon") painter.drawPolygon(pts.data(), static_cast<int>(pts.size()));
                                else painter.drawPolyline(pts.data(), static_cast<int>(pts.size()));
                                ++drawn;
                            }
                        } else if (kind == "path") {
                            std::string d_str = sh.get("d").as_string();
                            if (!d_str.empty()) {
                                QPainterPath p;
                                if (sh.get("fill_rule").as_string() == "winding") p.setFillRule(Qt::WindingFill);
                                if (parse_svg_path_into(d_str, p, rx, ry)) {
                                    painter.drawPath(p);
                                    ++drawn;
                                }
                            }
                        } else if (kind == "text") {
                            QFont f(QString(sh.get("font_family").as_string("Sans Serif")), -1, -1, sh.get("italic").as_bool(false));
                            f.setPixelSize(sh.get("font_size").as_int(32));
                            if (sh.get("bold").as_bool(false)) f.setWeight(75);
                            painter.setFont(f);
                            std::string tcol = sh.get("color").as_string();
                            if (tcol.empty()) tcol = fill_str.empty() ? "#000000" : fill_str;
                            painter.setPen(QPen(parseColor(tcol)));
                            int flags = 0;
                            std::string halign = sh.get("align").as_string("left");
                            if (halign == "center") flags |= Qt::AlignHCenter;
                            else if (halign == "right") flags |= Qt::AlignRight;
                            else flags |= Qt::AlignLeft;
                            std::string valign = sh.get("valign").as_string("top");
                            if (valign == "center" || valign == "middle") flags |= Qt::AlignVCenter;
                            else if (valign == "bottom") flags |= Qt::AlignBottom;
                            else flags |= Qt::AlignTop;
                            if (sh.get("word_wrap").as_bool(true)) flags |= Qt::TextWordWrap;
                            QRectF r(sh.get("x").as_double() - rx, sh.get("y").as_double() - ry,
                                     sh.get("width").as_double(rw), sh.get("height").as_double(rh));
                            painter.drawText(r, flags, QString(sh.get("text").as_string()));
                            ++drawn;
                        }
                    }
                }
                painter.end();

                if (needs_existing) {
                    QVector<net::Message> put_msgs;
                    net::makePutImageMessagesCompat(put_msgs, ctx_id, static_cast<uint32_t>(tgt->id), 1, rx, ry, img, false);
                    std::vector<net::Message> batch;
                    batch.push_back(net::makeUndoPointMessage(ctx_id));
                    batch.push_back(net::makeFillRectMessage(ctx_id, static_cast<uint32_t>(tgt->id), 0,
                                                             static_cast<uint32_t>(rx), static_cast<uint32_t>(ry),
                                                             static_cast<uint32_t>(rw), static_cast<uint32_t>(rh), QColor(Qt::black)));
                    const net::Message *arr = put_msgs.constData();
                    for (int i = 0; i < put_msgs.size(); ++i) batch.push_back(arr[i]);
                    send_cmds_and_sync(cli, pe, batch, defer_refresh);
                } else {
                    commit_qimage_to_layer(cli, pe, ctx_id, static_cast<uint32_t>(tgt->id), 1, rx, ry, img, defer_refresh);
                }
                result["drawn_count"] = json::Value(drawn);
            } else if (cmd == "add_vector_svg") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                std::string svg = params.get("svg").as_string();
                if (svg.empty() || svg.find("<svg") == std::string::npos) {
                    return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Invalid SVG: missing <svg> root")}});
                }
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                int cw = DP_canvas_state_width(raw_cs), ch = DP_canvas_state_height(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                DP_canvas_state_decref(raw_cs);

                std::string lname = params.get("layer_name").as_string();
                uint32_t layer_id = 0;
                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (tgt && !tgt->is_group) {
                    layer_id = static_cast<uint32_t>(tgt->id);
                } else {
                    layer_id = allocate_layer_id(layers, ctx_id);
                    std::string create_name = lname.empty() ? "Vector SVG" : lname;
                    std::vector<net::Message> cmsgs;
                    cmsgs.push_back(net::makeUndoPointMessage(ctx_id));
                    cmsgs.push_back(net::makeLayerTreeCreateMessage(ctx_id, layer_id, 0, 0, 0, 0, QString(create_name)));
                    send_cmds_and_sync(cli, pe, cmsgs, true);
                    if (tc) tc->setActiveLayer(static_cast<int>(layer_id));
                }

                QByteArray svg_ba(svg.data(), static_cast<int>(svg.size()));
                QSvgRenderer renderer(svg_ba);
                QImage img(cw, ch, QImage::Format_ARGB32_Premultiplied);
                img.fill(QColor(Qt::transparent));
                QPainter painter;
                painter.begin(&img);
                painter.setRenderHint(QPainter::Antialiasing, true);
                renderer.render(&painter, QRectF(0, 0, cw, ch));
                painter.end();

                commit_qimage_to_layer(cli, pe, ctx_id, layer_id, 1, 0, 0, img, defer_refresh);
                result["rendered"] = json::Value(true);
                result["layer_id"] = json::Value(layer_id);
            } else if (cmd == "apply_filter") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                wait_paint_sync(pe);
                DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                drawdance::CanvasState cs(raw_cs);
                int cw = DP_canvas_state_width(raw_cs), ch = DP_canvas_state_height(raw_cs);
                std::vector<LayerEntry> layers;
                collect_layers_rec(DP_canvas_state_layer_props_noinc(raw_cs), 0, layers);
                const LayerEntry *tgt = resolve_target_layer(layers, tc, params);
                if (!tgt || tgt->is_group) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Target layer not found")}});

                int rx = std::max(0, params.get("x").as_int(0));
                int ry = std::max(0, params.get("y").as_int(0));
                int rw = std::min(cw - rx, params.get("width").as_int(cw - rx));
                int rh = std::min(ch - ry, params.get("height").as_int(ch - ry));
                QImage img = cs.layerToFlatImage(tgt->id, QRect(rx, ry, rw, rh));
                if (img.isNull()) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Layer image is empty")}});
                img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
                apply_pixel_filter(img, params.get("filter_name").as_string("gaussian blur"), params.get("config"));

                QVector<net::Message> put_msgs;
                net::makePutImageMessagesCompat(put_msgs, ctx_id, static_cast<uint32_t>(tgt->id), 1, rx, ry, img, false);
                std::vector<net::Message> batch;
                batch.push_back(net::makeUndoPointMessage(ctx_id));
                batch.push_back(net::makeFillRectMessage(ctx_id, static_cast<uint32_t>(tgt->id), 0,
                                                         static_cast<uint32_t>(rx), static_cast<uint32_t>(ry),
                                                         static_cast<uint32_t>(rw), static_cast<uint32_t>(rh), QColor(Qt::black)));
                const net::Message *arr = put_msgs.constData();
                for (int i = 0; i < put_msgs.size(); ++i) batch.push_back(arr[i]);
                send_cmds_and_sync(cli, pe, batch, defer_refresh);
                result["applied"] = json::Value(true);
            } else if (cmd == "manage_annotations") {
                if (!dpe || !cli) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                std::string op = params.get("operation").as_string("create");
                uint16_t aid = static_cast<uint16_t>(params.get("id").as_int(0));
                std::vector<net::Message> msgs;
                msgs.push_back(net::makeUndoPointMessage(ctx_id));
                if (op == "create") {
                    if (aid == 0) {
                        wait_paint_sync(pe);
                        DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                        int next_elem = 1;
                        if (raw_cs) {
                            DP_AnnotationList *al = DP_canvas_state_annotations_noinc(raw_cs);
                            if (al) next_elem = DP_annotation_list_count(al) + 1;
                            DP_canvas_state_decref(raw_cs);
                        }
                        aid = static_cast<uint16_t>((static_cast<uint16_t>(ctx_id) << 8) | (next_elem & 0xFF));
                    }
                    int x = params.get("x").as_int(100), y = params.get("y").as_int(100);
                    uint16_t w = static_cast<uint16_t>(std::max(10, params.get("width").as_int(300)));
                    uint16_t h = static_cast<uint16_t>(std::max(10, params.get("height").as_int(120)));
                    msgs.push_back(net::makeAnnotationCreateMessage(ctx_id, aid, x, y, w, h));
                    if (params.has("text")) {
                        uint32_t bg = parseColor(params.get("background_color").as_string("#ffffff")).rgba();
                        msgs.push_back(net::makeAnnotationEditMessage(ctx_id, aid, bg, 0, 0, QString(params.get("text").as_string())));
                    }
                } else if (op == "edit") {
                    uint32_t bg = parseColor(params.get("background_color").as_string("#ffffff")).rgba();
                    msgs.push_back(net::makeAnnotationEditMessage(ctx_id, aid, bg, 0, 0, QString(params.get("text").as_string())));
                } else if (op == "reshape") {
                    msgs.push_back(net::makeAnnotationReshapeMessage(
                        ctx_id, aid, params.get("x").as_int(0), params.get("y").as_int(0),
                        static_cast<uint16_t>(params.get("width").as_int(200)),
                        static_cast<uint16_t>(params.get("height").as_int(100))));
                } else if (op == "delete") {
                    msgs.push_back(net::makeAnnotationDeleteMessage(ctx_id, aid));
                }
                send_cmds_and_sync(cli, pe, msgs, defer_refresh);
                result["annotation_id"] = json::Value(static_cast<int>(aid));
            } else if (cmd == "manage_selection") {
                if (!doc) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active document")}});
                std::string op = params.get("operation").as_string("select_rect");
                if (op == "select_all") doc->selectAll();
                else if (op == "clear") doc->selectNone(true);
                else if (op == "invert") doc->selectInvert();
                else if (op == "clear_area") doc->clearArea();
                else if (op == "fill") {
                    QColor c = parseColor(params.get("color").as_string(), fg_color_);
                    int bm = parse_blend_mode(params.get("blending_mode").as_string("normal"), 1);
                    float fop = static_cast<float>(params.get("opacity").as_double(1.0));
                    doc->fillArea(c, static_cast<DP_BlendMode>(bm), fop);
                } else {
                    QRect r(params.get("x").as_int(0), params.get("y").as_int(0),
                            std::max(1, params.get("width").as_int(100)),
                            std::max(1, params.get("height").as_int(100)));
                    QImage mask(r.width(), r.height(), QImage::Format_ARGB32_Premultiplied);
                    mask.fill(QColor(Qt::black));
                    doc->selectOp(0, r, mask);
                }
                if (pe && !defer_refresh) wait_paint_sync(pe);
                result["ok"] = json::Value(true);
            } else if (cmd == "control_ui_and_view") {
                if (params.get("undo").as_bool(false) && doc) doc->undo();
                if (params.get("redo").as_bool(false) && doc) doc->redo();
                if (params.has("resize_canvas") && params.get("resize_canvas").is_object() && doc) {
                    const auto &rc = params.get("resize_canvas");
                    doc->sendResizeCanvas(rc.get("top").as_int(0), rc.get("right").as_int(0),
                                          rc.get("bottom").as_int(0), rc.get("left").as_int(0));
                }
                if (params.has("set_background_color") && doc) {
                    doc->sendCanvasBackground(parseColor(params.get("set_background_color").as_string("#ffffff"), QColor(Qt::white)));
                }
                if (params.has("foreground_service")) {
                    set_android_foreground_service(params.get("foreground_service").as_bool(true), g_mcp_port);
                }
                if (params.get("request_battery_exemption").as_bool(false)) {
                    result["battery_exemption_requested"] = json::Value(request_android_battery_exemption());
                }
                if (widgets::CanvasView *cv = find_canvas_view(mw)) {
                    if (params.has("zoom_level")) cv->setZoom(params.get("zoom_level").as_double(1.0));
                    if (params.get("zoom_to_fit").as_bool(false)) cv->zoomToFit();
                    if (params.get("reset_zoom").as_bool(false)) cv->resetZoomCenter();
                    if (params.has("rotation")) cv->setRotation(params.get("rotation").as_double(0.0));
                    if (params.has("mirror")) cv->setViewMirror(params.get("mirror").as_bool(false));
                    if (params.has("flip")) cv->setViewFlip(params.get("flip").as_bool(false));
                }
                if (params.has("action_id")) {
                    std::string aid = params.get("action_id").as_string();
                    QList<void *> acts;
                    qt_qFindChildren_helper(mw, QString(), QAction::staticMetaObject, &acts, Qt::FindChildrenRecursively);
                    for (int i = 0; i < acts.size(); ++i) {
                        QAction *a = static_cast<QAction *>(acts.at(i));
                        if (a && a->objectName().toStd() == aid) { a->activate(QAction::Trigger); break; }
                    }
                }
                if (params.get("list_actions").as_bool(false)) {
                    json::Array aarr;
                    QList<void *> acts;
                    qt_qFindChildren_helper(mw, QString(), QAction::staticMetaObject, &acts, Qt::FindChildrenRecursively);
                    for (int i = 0; i < acts.size(); ++i) {
                        QAction *a = static_cast<QAction *>(acts.at(i));
                        if (a && !a->objectName().toStd().empty()) aarr.push_back(json::Value(a->objectName().toStd()));
                    }
                    result["actions"] = json::Value(std::move(aarr));
                }
                if (pe && !defer_refresh) wait_paint_sync(pe);
                result["ok"] = json::Value(true);
            } else if (cmd == "get_canvas_screenshot") {
                std::string target = params.get("target").as_string("canvas");
                int max_dim = params.get("max_dimension").as_int(1024);
                std::string out_path = params.get("output_path").as_string("/data/user/0/com.agy/files/.gemini/drawpile_screenshot.png");
                std::string fmt = params.get("format").as_string("png");
                bool is_jpg = (fmt == "jpeg" || fmt == "jpg" || fmt == "JPEG" || fmt == "JPG");
                const char *qt_fmt = is_jpg ? "JPEG" : "PNG";
                int quality = params.get("quality").as_int(is_jpg ? 85 : -1);

                QImage img;
                if (target == "window" && is_android_screen_ready_for_view() &&
                    QGuiApplication::applicationState() == Qt::ApplicationActive) {
                    QPixmap pm = mw->grab();
                    img = pm.toImage();
                } else {
                    if (target == "window") result["fallback_target"] = json::Value("canvas");
                    if (!dpe) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("No active canvas")}});
                    wait_paint_sync(pe);
                    DP_CanvasState *raw_cs = DP_paint_engine_view_canvas_state_inc(dpe);
                    if (!raw_cs) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Canvas state is null")}});
                    drawdance::CanvasState cs(raw_cs);
                    img = cs.toFlatImage(true, true, nullptr, nullptr, QColor());
                }
                if (img.isNull()) return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("Screenshot image is null")}});
                if (max_dim > 0) {
                    img = img.scaled(QSize(max_dim, max_dim), Qt::KeepAspectRatio, Qt::SmoothTransformation);
                }
                QByteArray img_bytes;
                QBuffer buf(&img_bytes);
                buf.open(QIODevice::WriteOnly);
                img.save(&buf, qt_fmt, quality);
                buf.close();

                QByteArray b64 = img_bytes.toBase64();
                result["file_path"] = json::Value(out_path);
                result["mime_type"] = json::Value(is_jpg ? "image/jpeg" : "image/png");
                result["image_base64"] = json::Value(std::string(b64.constData(), static_cast<size_t>(b64.size())));
                result["bytes"] = json::Value(img_bytes.size());
            } else if (cmd == "batch_commands") {
                const json::Value &cmds = params.get("commands");
                if (!cmds.is_array()) {
                    return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("'commands' must be an array")}});
                }
                bool refresh_once = params.get("refresh_once").as_bool(true);
                bool continue_on_error = params.get("continue_on_error").as_bool(false);
                json::Array results_arr;
                int ok_count = 0;
                for (const auto &item : cmds.a) {
                    std::string sub_resp_str = dispatch_command(json::dump(item), refresh_once);
                    json::Value sub_resp;
                    if (json::parse(sub_resp_str, sub_resp)) {
                        results_arr.push_back(sub_resp);
                        if (sub_resp.get("status").as_string() == "success") {
                            ++ok_count;
                        } else if (!continue_on_error) {
                            if (refresh_once && pe) wait_paint_sync(pe);
                            result["results"] = json::Value(std::move(results_arr));
                            result["completed_count"] = json::Value(ok_count);
                            result["stopped_on_error"] = json::Value(true);
                            return json::dump(json::Object{
                                {"status", json::Value("error")},
                                {"error", json::Value(sub_resp.get("error").as_string("Sub-command failed"))},
                                {"result", json::Value(std::move(result))}
                            });
                        }
                    }
                }
                if (refresh_once && pe) wait_paint_sync(pe);
                result["results"] = json::Value(std::move(results_arr));
                result["completed_count"] = json::Value(ok_count);
            } else {
                return json::dump(json::Object{
                    {"status", json::Value("error")},
                    {"error", json::Value("Unknown command: " + cmd)}
                });
            }
        } catch (...) {
            return json::dump(json::Object{{"status", json::Value("error")}, {"error", json::Value("C++ exception")}});
        }

        return json::dump(json::Object{
            {"status", json::Value("success")},
            {"result", json::Value(std::move(result))}
        });
    }

public:
    DrawpileMcpBridge() : QObject(nullptr) {}

    void start_polling() {
        timer_id_ = startTimer(500);
        try_init_ui();
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        if (!watched || !event) return false;
        if (static_cast<int>(event->t) == QEvent::MouseButtonRelease && watched == btn_mcp_) {
            bool fgs_live = is_android_foreground_service_running();
            if (!fgs_live) fgs_live = set_android_foreground_service(true, g_mcp_port);
            if (!is_android_battery_opt_ignored()) request_android_battery_exemption();
            btn_mcp_->setStyleSheet(QString(
                fgs_live
                    ? "QToolButton { background: #1f4d36; color: #d1fae5; border: 1px solid #34d399; border-radius: 5px; padding: 4px 8px; font-size: 11px; }"
                    : "QToolButton { background: #6e3b12; color: #fef3c7; border: 1px solid #f59e0b; border-radius: 5px; padding: 4px 8px; font-size: 11px; }"
            ));
            return true;
        }
        return false;
    }

    void timerEvent(QTimerEvent *e) override {
        if (e && e->timerId() == timer_id_) try_init_ui();
    }

    void process_request(const std::shared_ptr<McpRequest> &req) {
        if (!req || req->cancelled.load()) return;
        dispatching_ = true;
        g_in_flight_requests.fetch_add(1);
        g_total_requests.fetch_add(1);
        touch_android_wakelock(600000);
        std::string resp = dispatch_command(req->req_json);
        g_in_flight_requests.fetch_sub(1);
        dispatching_ = false;

        pthread_mutex_lock(&req->mu);
        req->resp_json = std::move(resp);
        req->done = true;
        pthread_cond_signal(&req->cv);
        pthread_mutex_unlock(&req->mu);

        if (!deferred_queue_.empty()) {
            QCoreApplication::postEvent(this, new QEvent(kDrainQueueEventType));
        }
    }

    void customEvent(QEvent *e) override {
        if (!e) return;
        int et = static_cast<int>(e->t);
        if (et == static_cast<int>(kInitEventType)) {
            start_polling();
        } else if (et == static_cast<int>(kMcpEventType)) {
            auto *me = static_cast<McpEvent *>(e);
            if (!me->req) return;
            if (dispatching_) { deferred_queue_.push_back(me->req); return; }
            process_request(me->req);
        } else if (et == static_cast<int>(kDrainQueueEventType)) {
            if (!dispatching_ && !deferred_queue_.empty()) {
                auto req = std::move(deferred_queue_.front());
                deferred_queue_.pop_front();
                process_request(req);
            }
        }
    }
};

static std::atomic<DrawpileMcpBridge *> g_bridge{nullptr};

static void *ui_init_thread(void *) {
    while (true) {
        QWidget *mw = QCoreApplication::instance() ? find_main_window() : nullptr;
        if (mw && QCoreApplication::instance()) {
            if (!g_bridge.load()) {
                LOGI("Found Drawpile MainWindow=%p, attaching DrawpileMcpBridge", mw);
                auto *br = new DrawpileMcpBridge();
                br->moveToThread(mw->thread());
                g_bridge.store(br);
                QCoreApplication::postEvent(br, new QEvent(kInitEventType));
            }
            return nullptr;
        }
        usleep(200000);
    }
    return nullptr;
}

static bool send_all(int cfd, const std::string &data) {
    size_t sent = 0;
    while (sent < data.size()) {
        ssize_t w = send(cfd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR) continue;
            return false;
        }
        sent += static_cast<size_t>(w);
    }
    return true;
}

static void *handle_client_thread(void *arg) {
    int cfd = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    struct timeval tv{60, 0};
    setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::string buf;
    char tmp[8192];
    static constexpr size_t kMaxFrameBytes = 32 * 1024 * 1024;

    while (true) {
        ssize_t n = recv(cfd, tmp, sizeof(tmp), 0);
        if (n < 0 && errno == EINTR) continue;
        bool eof = (n <= 0);
        if (n > 0) {
            if (buf.size() + static_cast<size_t>(n) > kMaxFrameBytes) {
                send_all(cfd, "{\"status\":\"error\",\"error\":\"Request exceeds 32MB limit\"}\n");
                break;
            }
            buf.append(tmp, static_cast<size_t>(n));
        }

        while (true) {
            size_t nl = buf.find('\n');
            std::string line;
            if (nl != std::string::npos) {
                line = buf.substr(0, nl);
                buf.erase(0, nl + 1);
            } else if (eof && !buf.empty()) {
                line = std::move(buf);
                buf.clear();
            } else {
                break;
            }
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;

            touch_android_wakelock(600000);

            json::Value probe;
            std::string cmd_name;
            int timeout_ms = 45000;
            if (json::parse(line, probe) && probe.is_object()) {
                cmd_name = probe.get("command").as_string();
                if (cmd_name.empty()) cmd_name = probe.get("type").as_string();
                if (probe.has("timeout_ms")) {
                    timeout_ms = std::max(100, std::min(180000, probe.get("timeout_ms").as_int(45000)));
                }
            }

            std::string resp;
            DrawpileMcpBridge *br = g_bridge.load();
            if (cmd_name == "ping") {
                resp = json::dump(json::Object{
                    {"status", json::Value("success")},
                    {"result", json::Object{
                        {"ui_ready", json::Value(g_ui_ready.load())},
                        {"mcp_port", json::Value(g_mcp_port)},
                        {"foreground_service_active", json::Value(g_fgs_active.load())},
                        {"in_flight_requests", json::Value(g_in_flight_requests.load())},
                        {"total_requests", json::Value(static_cast<double>(g_total_requests.load()))}
                    }}
                });
            } else if (!QCoreApplication::instance() || !br) {
                resp = json::dump(json::Object{
                    {"status", json::Value("error")},
                    {"error", json::Value("Drawpile Qt application still starting")}
                });
            } else {
                auto req = std::make_shared<McpRequest>();
                req->req_json = std::move(line);
                req->timeout_ms = timeout_ms;
                QCoreApplication::postEvent(br, new McpEvent(req));

                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                int64_t total_ns = static_cast<int64_t>(ts.tv_nsec) + static_cast<int64_t>(timeout_ms) * 1000000LL;
                ts.tv_sec += static_cast<time_t>(total_ns / 1000000000LL);
                ts.tv_nsec = static_cast<long>(total_ns % 1000000000LL);

                pthread_mutex_lock(&req->mu);
                int rc = 0;
                while (!req->done && rc != ETIMEDOUT) {
                    rc = pthread_cond_timedwait(&req->cv, &req->mu, &ts);
                }
                if (req->done) {
                    resp = std::move(req->resp_json);
                } else {
                    req->cancelled.store(true);
                    char errbuf[128];
                    snprintf(errbuf, sizeof(errbuf), "Timed out waiting for Drawpile main thread (%dms)", timeout_ms);
                    resp = json::dump(json::Object{
                        {"status", json::Value("error")},
                        {"error", json::Value(errbuf)}
                    });
                }
                pthread_mutex_unlock(&req->mu);
            }

            resp.push_back('\n');
            if (!send_all(cfd, resp)) {
                close(cfd);
                return nullptr;
            }
        }
        if (eof) break;
    }
    close(cfd);
    return nullptr;
}

static void *mcp_server_thread(void *) {
    signal(SIGPIPE, SIG_IGN);

    pthread_t ui_th;
    if (pthread_create(&ui_th, nullptr, ui_init_thread, nullptr) == 0) {
        pthread_detach(ui_th);
    }

    int sfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sfd < 0) {
        LOGE("socket() failed: %d", errno);
        return nullptr;
    }
    int opt = 1;
    setsockopt(sfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
#ifdef SO_REUSEPORT
    setsockopt(sfd, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt));
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(g_mcp_port));
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    bool bound = false;
    for (int attempt = 0; attempt < 60; ++attempt) {
        if (bind(sfd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0) {
            bound = true;
            break;
        }
        LOGE("bind 127.0.0.1:%d attempt %d failed (errno=%d), retrying...", g_mcp_port, attempt + 1, errno);
        usleep(500000);
    }
    if (!bound || listen(sfd, 32) < 0) {
        LOGE("bind/listen on 127.0.0.1:%d failed permanently (errno=%d)", g_mcp_port, errno);
        close(sfd);
        return nullptr;
    }
    LOGI("Drawpile MCP TCP server listening on 127.0.0.1:%d", g_mcp_port);

    while (true) {
        int cfd = accept(sfd, nullptr, nullptr);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            usleep(50000);
            continue;
        }
        pthread_t ct;
        if (pthread_create(&ct, nullptr, handle_client_thread, reinterpret_cast<void *>(static_cast<intptr_t>(cfd))) == 0) {
            pthread_detach(ct);
        } else {
            close(cfd);
        }
    }
    return nullptr;
}

__attribute__((constructor))
static void drawpile_mcp_init() {
    const char *port_env = getenv("DRAWPILE_MCP_PORT");
    if (port_env && *port_env) {
        int p = std::atoi(port_env);
        if (p > 0 && p <= 65535) g_mcp_port = p;
    }
    setenv("QT_BLOCK_EVENT_LOOPS_WHEN_SUSPENDED", "0", 1);
    LOGI("Drawpile MCP bridge initializing (port=%d, bg_loop=1)", g_mcp_port);

    pthread_t th;
    if (pthread_create(&th, nullptr, mcp_server_thread, nullptr) == 0) {
        pthread_detach(th);
    }
}
