#ifndef SHIZUKU_OBJECT_BOUNDS_HPP
#define SHIZUKU_OBJECT_BOUNDS_HPP

#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include "shizuku/core_num.hpp"

namespace shizuku {

enum class grant_access : uint8_t {
  NONE = 0,
  READ_ONLY = 1,
  READ_WRITE = 2,
};

// object が触れる範囲。[base, limit)。limit == 0 は「無し」。
struct address_range {
  uintptr_t base = 0, limit = 0;
};
enum bounds_attribute : uint32_t { BOUNDS_NONE = 0, BOUNDS_DEVICE_ACCESS = 1 };
struct object_bounds {
  address_range code, data, mmio;
  uint32_t attributes = BOUNDS_NONE;
};
enum class bounds_error : uint8_t { OK, BAD_ID, BUSY, EXHAUSTED, NOT_REPRESENTABLE, NOT_PERMITTED };

// stack 窓を持つ arch は窓の形を宣言する。true: 下端は stack の底に固定し、上端を入場の記録から引く
// (fault で伸ばさない)。false: caller SP の下の刻みで開き、fault で下へ伸ばす。
template <class A>
concept stack_window_shape_declared = !A::HAS_STACK_WINDOW || requires {
  requires std::same_as<decltype(A::STACK_WINDOW_FIXED_BOTTOM), const bool>;
};

template <class A>
concept protection_capabilities_declared = requires {
  requires std::same_as<decltype(A::HAS_OBJECT_PROTECTION), const bool>;
  requires std::same_as<decltype(A::PROTECTION_GRANULE_BYTES), const uint32_t>;
  requires std::same_as<decltype(A::HAS_OBJECT_CODE_RANGE), const bool>;
  requires std::same_as<decltype(A::HAS_OBJECT_USER_ENTRY), const bool>;
  requires std::same_as<decltype(A::REBUILDS_UNPRIVILEGED_RESUME_FRAME), const bool>;
  requires std::same_as<decltype(A::GRANT_ACCESS), const grant_access>;
  requires std::same_as<decltype(A::GRANT_ROUNDS_OUTWARD), const bool>;
  requires std::same_as<decltype(A::GRANT_CLEARED_BY_RESUME_FRAME), const bool>;
  requires std::same_as<decltype(A::OBJECT_WINDOW_AT_RESUME), const bool>;
  requires std::same_as<decltype(A::HAS_STACK_WINDOW), const bool>;
  requires std::same_as<decltype(A::context_t::HAS_STACK_WINDOW), const bool>;
  requires A::HAS_STACK_WINDOW == A::context_t::HAS_STACK_WINDOW;
  requires std::same_as<decltype(A::STACK_WINDOW_ALIGN), const uintptr_t>;
  requires std::same_as<decltype(A::RESTRICT_UNPRIVILEGED_CREATE), const bool>;
  // 非特権が渡した番地をカーネルが読み書きする前に arch の判定へ通すか。
  requires std::same_as<decltype(A::CHECKS_USER_POINTERS), const bool>;
};

template <class A>
concept protection_switch_ops =
    requires(uintptr_t address) {
      { A::encode_stack_window(address, address).rbar } -> std::convertible_to<uint32_t>;
      { A::encode_stack_window(address, address).rlar } -> std::convertible_to<uint32_t>;
    } &&
    ((arch_has_core_num<A> &&
      requires(typename A::context_t &context, typename A::exception_frame_t &frame,
               uint32_t id, bool flag, core_arg_t<A> core) {
        { A::switch_callee_protection(context, frame, id, flag, core) } -> std::same_as<void>;
        { A::switch_caller_protection(id, core) } -> std::same_as<void>;
      }) ||
     (!arch_has_core_num<A> &&
      requires(typename A::context_t &context, typename A::exception_frame_t &frame,
               uint32_t id, bool flag) {
        { A::switch_callee_protection(context, frame, id, flag) } -> std::same_as<void>;
        { A::switch_caller_protection(id) } -> std::same_as<void>;
      }));

template <class A>
concept protection_backend =
    protection_capabilities_declared<A> &&
    (!A::HAS_OBJECT_PROTECTION || protection_switch_ops<A>) &&
    (!A::CHECKS_USER_POINTERS ||
     requires(const typename A::context_t &context, uintptr_t address) {
       { A::caller_may_access(context, address, address, false) } -> std::same_as<bool>;
       { A::user_string_allowed(address, address) } -> std::same_as<bool>;
     }) &&
    // 共通の表が呼ぶ口: 範囲をレジスタ値へ変える、レジスタへ書く、何も許さない値。
    (!A::HAS_OBJECT_PROTECTION ||
     requires(const object_bounds &bounds, typename A::protection_image &image, uint32_t core) {
       { A::encode_object_image(bounds, image) } -> std::same_as<bool>;
       { A::write_object_image(image, core) } -> std::same_as<void>;
       { A::mmio_permitted(bounds.mmio) } -> std::same_as<bool>;
       { A::EMPTY_IMAGE } -> std::convertible_to<const typename A::protection_image &>;
     }) &&
    (!A::HAS_OBJECT_USER_ENTRY ||
     requires(typename A::exception_frame_t &frame, uintptr_t pc, uint32_t id) {
       { A::set_entry_for_object(frame, pc, id) } -> std::same_as<void>;
     }) &&
    (!A::REBUILDS_UNPRIVILEGED_RESUME_FRAME ||
     requires(typename A::exception_frame_t &frame, uintptr_t sp, uintptr_t top, bool scrub) {
       { A::trusted_stack_top() } -> std::same_as<uintptr_t>;
       { A::set_unprivileged_resume_metadata(frame, sp, top, scrub) } -> std::same_as<void>;
     });

template <class A, bool REQUIRED>
concept protection_config_ok =
    protection_backend<A> &&
    (A::HAS_OBJECT_PROTECTION == REQUIRED) &&
    (A::HAS_OBJECT_PROTECTION == (A::PROTECTION_GRANULE_BYTES != 0u)) &&
    (!A::HAS_OBJECT_CODE_RANGE || A::HAS_OBJECT_PROTECTION) &&
    (!A::HAS_STACK_WINDOW || A::HAS_OBJECT_PROTECTION) &&
    (!A::OBJECT_WINDOW_AT_RESUME || A::HAS_OBJECT_PROTECTION) &&
    (!A::HAS_OBJECT_PROTECTION || A::GRANT_ACCESS != grant_access::NONE);

namespace protection_detail {

template <class A, bool REQUIRED>
consteval bool matches_required() {
  if constexpr (protection_backend<A>) {
    return A::HAS_OBJECT_PROTECTION == REQUIRED;
  } else {
    return true;
  }
}

template <class A>
consteval bool granule_consistent() {
  if constexpr (protection_backend<A>) {
    return A::HAS_OBJECT_PROTECTION == (A::PROTECTION_GRANULE_BYTES != 0u);
  } else {
    return true;
  }
}

template <class A>
consteval bool code_range_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_OBJECT_CODE_RANGE || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool stack_window_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_STACK_WINDOW || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool window_at_resume_valid() {
  if constexpr (protection_backend<A>) {
    return !A::OBJECT_WINDOW_AT_RESUME || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool grant_access_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_OBJECT_PROTECTION || A::GRANT_ACCESS != grant_access::NONE;
  } else {
    return true;
  }
}

} // namespace protection_detail

template <class A, bool REQUIRED>
struct protection_check {
  static_assert(protection_backend<A>,
                "能力を宣言し、有るなら関数も用意すること");
  static_assert(protection_detail::matches_required<A, REQUIRED>(),
                "製品の構成と arch の保護が食い違う");
  static_assert(protection_detail::granule_consistent<A>(),
                "HAS_OBJECT_PROTECTION と PROTECTION_GRANULE_BYTES が食い違う");
  static_assert(protection_detail::code_range_valid<A>(),
                "HAS_OBJECT_CODE_RANGE は HAS_OBJECT_PROTECTION が必要");
  static_assert(protection_detail::stack_window_valid<A>(),
                "HAS_STACK_WINDOW は HAS_OBJECT_PROTECTION が必要");
  static_assert(stack_window_shape_declared<A>,
                "stack 窓を持つ arch は STACK_WINDOW_FIXED_BOTTOM を宣言すること");
  static_assert(protection_detail::window_at_resume_valid<A>(),
                "OBJECT_WINDOW_AT_RESUME は HAS_OBJECT_PROTECTION が必要");
  static_assert(protection_detail::grant_access_valid<A>(),
                "保護ありの構成で GRANT_ACCESS == NONE は不可");
};

} // namespace shizuku

namespace shizuku::object_bounds_detail {

template <bool ReadOwner, class Window, class Load>
[[gnu::always_inline]] inline bool snapshot_window(const Window &window, const uint32_t &seq,
                                                    Window &copy, uint32_t &version, Load load) {
  const uint32_t before = load(seq);
  if (before & 1u) return false;
  if constexpr (ReadOwner) copy.owner_id = load(window.owner_id);
  copy.data.rbar = load(window.data.rbar);
  copy.data.rlar = load(window.data.rlar);
  copy.mmio.rbar = load(window.mmio.rbar);
  copy.mmio.rlar = load(window.mmio.rlar);
  version = load(seq);
  return before == version && !(version & 1u);
}

template <class Window, unsigned Count, class Acquire, class Load, class Apply>
[[gnu::always_inline]] inline void ensure_window(
    uint32_t id, uint32_t &programmed, uint32_t &programmed_seq,
    const Window (&windows)[Count], const uint32_t (&seq)[Count],
    Acquire acquire, Load load, Apply apply) {
  uint32_t version;
  if (id < Count) {
    if (programmed == id) {
      version = acquire(seq[id]);
      if (!(version & 1u) && programmed_seq == version) return;
    }
    // 作業用の image は張り直すときだけ初期化する (何も書かない通り道に memset を置かない)。
    Window copy{};
    if (snapshot_window<false>(windows[id], seq[id], copy, version, load)) {
      apply(copy);
      programmed = id;
      programmed_seq = version;
      return;
    }
  }
  apply(Window{});
  programmed = UINT32_MAX;
}

struct ignore_write {
  [[gnu::always_inline]] void operator()(uint32_t, uint32_t) const {}
};

// 入口表は素の配列にする: std::array::operator[] は弱い最適化で関数呼出しになる。
template <size_t Count> struct entry_array { void (*value[Count])(); };

template <size_t Count>
constexpr entry_array<Count> filled_entries(void (*value)()) {
  entry_array<Count> entries{};
  for (auto &entry : entries.value) entry = value;
  return entries;
}

} // namespace shizuku::object_bounds_detail

namespace shizuku {

// object の範囲の表。ARCH は範囲をレジスタ値 (protection_image) に直す encode_object_image と、
// それを書く write_object_image だけを持つ。登録・版・「同じなら書かない」の判断はここ。
//   version[id]: 0 = 未登録、奇数 = 書込み中、偶数 = 公開済み。image と bounds を同じ版で守る。
//   programmed_*: いまこのコアに張ってある object と版 (1 コアは programmed_one)。自コアの例外の中だけで触る。
//   行を書き換える口は set と revoke だけ (入口は set_user_entry)。arch / chip は列を直接書かない。
//
// ARCH::OBJECT_IMAGE_TWO_FACES の構成 (2 コア + doorbell) は image を 2 面持ち、切替えは版を見ない:
//   書き手: 版を奇数に (書き手どうしの排他) → 使っていない面を書く → current を release で切り替える
//           → ARCH::object_image_quiesce() → 版を偶数に。旧面は、次の書き手が書くまでに猶予期間が
//           必ず 1 回終わっている。set / revoke は thread mode・割込み可でだけ呼べる。
//   読み手: 同じ object なら何も書かない。違えば current の面を読んで書く (例外の中だけ)。
//   コアごと: doorbell のハンドラが refresh(core) で張ってある object を書き直す (走り続けている
//           object にも、登録し直し・取消しが返る前に新しい窓が届く)。
template <class ARCH, size_t N, unsigned CORES> class object_bounds_table {
  static constexpr uint32_t kNone = UINT32_MAX;
  static constexpr std::array<uint32_t, CORES == 1 ? 0 : CORES> none() {
    std::array<uint32_t, CORES == 1 ? 0 : CORES> ids{};
    for (auto &id : ids) id = kNone;
    return ids;
  }

public:
  using image_type = typename ARCH::protection_image;
  static constexpr size_t kRows = N;
  // 版・image の列は version_of / image_of で引く。2 コアの構成はこの 2 つの配列が実体。
  // 1 コアの構成は実体を one_core に置き、この 2 つは使わない (大きさ 1、定義も出ない)。
  static inline uint32_t version[CORES == 1 ? 1 : N] = {};
  static inline image_type image[CORES == 1 ? 1 : N] = {};
  static inline object_bounds bounds[N] = {};
  static inline std::array<uint32_t, CORES == 1 ? 0 : CORES> programmed_id = none();
  static inline std::array<uint32_t, CORES == 1 ? 0 : CORES> programmed_version = {};
  static inline uint32_t s_window_epoch = 1;

  // 行数は 2 の冪: 入口の添字 id & (kEntrySlots-1) に範囲検査の枝を足さないため。
  static constexpr size_t kEntrySlots = std::bit_ceil(N);

  [[gnu::always_inline]] static inline uint32_t &version_of(uint32_t id) {
    if constexpr (CORES == 1) return one_core<>.version[id];
    else return version[id];
  }
  static const image_type &image_of(uint32_t id) { return image_ref(id); }

  static constexpr bool two_faces() {
    if constexpr (requires { ARCH::OBJECT_IMAGE_TWO_FACES; })
      return CORES > 1 && ARCH::OBJECT_IMAGE_TWO_FACES;
    else
      return false;
  }
  // 2 面の構成の実体 (image は使わない)。変数 template: 使う構成だけ定義が出る。
  template <class A = ARCH>
  static inline image_type faces[N][2] = {};
  template <class A = ARCH>
  static inline uint8_t current[N] = {};

  // このコアに張ってある object の窓を、いま公開されている面で書き直す (doorbell のハンドラ)。
  static void refresh(uint32_t core)
    requires(CORES > 1)
  {
    const uint32_t id = programmed_id[core];
    if (id == kNone) return;
    programmed_id[core] = kNone;
    activate(id, core);
  }

  // 登録・登録し直し (特権、thread mode)。失敗したら表も版も変えない。
  static bounds_error set(uint32_t id, const object_bounds &value) {
    if (id >= N) return bounds_error::BAD_ID;
    // code の範囲で実行を縛る構成では、id 0 (カーネル) を非特権の object として登録させない。
    if constexpr (ARCH::HAS_OBJECT_CODE_RANGE) {
      if (id == 0) return bounds_error::BAD_ID;
    }
    if (value.mmio.limit != 0 && (value.attributes & BOUNDS_DEVICE_ACCESS) == 0)
      return bounds_error::NOT_PERMITTED;
    if (value.mmio.limit != 0 && !ARCH::mmio_permitted(value.mmio)) return bounds_error::NOT_PERMITTED;
    image_type next{};
    if (!ARCH::encode_object_image(value, next)) return bounds_error::NOT_REPRESENTABLE;
    return publish(id, value, next);
  }

  // 空の image を新しい版で公開する。
  static bounds_error revoke(uint32_t id) {
    if (id >= N) return bounds_error::BAD_ID;
    return publish(id, object_bounds{}, ARCH::EMPTY_IMAGE);
  }

  // 登録済みで書込み中でなければ、元の範囲と版を返す。
  static bool read(uint32_t id, object_bounds &out, uint32_t &seen) {
    if (id >= N) return false;
    const uint32_t before = load(version_of(id));
    if (before == 0 || (before & 1u)) return false;
    const object_bounds &row = bounds[id];
    load_range(row.code, out.code);
    load_range(row.data, out.data);
    load_range(row.mmio, out.mmio);
    out.attributes = load(row.attributes);
    seen = load(version_of(id));
    return before == seen;
  }

  // 切替え (速い経路)。同じ object の同じ版なら何も書かない。書込み中・版の不一致・範囲外の id は
  // 空の image を張り、次の呼出しで必ず張り直す。
  // always_inline: 配置と inline の境界は、呼ぶ側 (arch の ensure_object_window) が決める。
  //
  // 1 コアの構成は bool を返す。false = 空の image を張った (未登録・書込み中・範囲外)。activate は
  // 割込み停止中に呼ばれ、書き手と並走しないので、写しを取らず表の image をそのまま書く。
  // on_write(id, version) は 1 コアの構成だけ: 公開済みの行を書き直した直後に呼ぶ (版ごとの追加検査を置く所)。
  template <class OnWrite = object_bounds_detail::ignore_write>
  [[gnu::always_inline]] static inline auto activate(uint32_t id, uint32_t core, OnWrite on_write = {}) {
    if constexpr (CORES == 1) {
      if (__builtin_expect(id < N, 1)) {
        const uint32_t seen = load(version_of(id));
        if (__builtin_expect(programmed_one.id == id && programmed_one.version == seen, 1))
          return true;
        if (seen != 0 && !(seen & 1u)) {
          ARCH::write_object_image(image_ref(id), core);
          programmed_one.id = id;
          programmed_one.version = seen;
          on_write(id, seen);
          return true;
        }
      }
      ARCH::write_object_image(ARCH::EMPTY_IMAGE, core);
      programmed_one.id = kNone;
      return false;
    } else {
      activate_shared(id, core);
    }
  }

  // 2 面の構成で、arch が窓を別の経路 (再開の一括書込み) で張るときの読み口。公開中の面を返し、
  // このコアに id を張ったことにする (doorbell の refresh が書き直し、次の activate は書かない)。
  [[gnu::always_inline]] static inline const image_type &take_image(uint32_t id, uint32_t core)
    requires(two_faces())
  {
    if (__builtin_expect(id < N, 1)) {
      programmed_id[core] = id;
      return image_ref(id);
    }
    programmed_id[core] = kNone;
    return ARCH::EMPTY_IMAGE;
  }

  // arch が保存しておいた窓 (再開の像) を書き戻したとき、その像の object をこのコアに張ったことにする。
  // 像の世代が window_epoch と同じとき (= どの面もその後に切り替わっていない) だけ呼ぶ。
  [[gnu::always_inline]] static inline void mark_programmed(uint32_t id, uint32_t core)
    requires(two_faces())
  {
    programmed_id[core] = id < N ? id : kNone;
  }

  // 窓の世代: 2 面の構成で、どれかの窓の面 (この表の image、または貸与窓) を切り替えるたびに進む。
  // arch が保存しておいた窓は、保存したときの世代が今と同じときだけ使える。0 は「保存なし」で取らない。
  // 書き手は面を切り替えてから進める (release)。読み手は面より先に世代を読む (acquire)。
  [[gnu::always_inline]] static inline uint32_t window_epoch() {
    return __atomic_load_n(&s_window_epoch, __ATOMIC_ACQUIRE);
  }
  static void advance_window_epoch() {
    if (__atomic_add_fetch(&s_window_epoch, 1u, __ATOMIC_RELEASE) == 0)
      __atomic_add_fetch(&s_window_epoch, 1u, __ATOMIC_RELEASE);
  }

  // code の範囲と入口を持つ構成だけ: id が U へ入れる登録 (範囲と入口の両方) を持つか。入口は範囲を
  // 公開してからしか登録できず、set / revoke が消すので、入口の 1 語で分かる。範囲そのものは
  // activate が版で確かめる。
  [[gnu::always_inline]] static inline bool enterable(uint32_t id) {
    static_assert(ARCH::HAS_OBJECT_CODE_RANGE);
    return id < N && user_entry_of(id) != 0;
  }

private:
  [[gnu::always_inline]] static inline void activate_shared(uint32_t id, uint32_t core) {
    if constexpr (two_faces()) {
      if (__builtin_expect(id < N, 1)) {
        if (programmed_id[core] == id) return;
        ARCH::write_object_image(image_ref(id), core);
        programmed_id[core] = id;
        return;
      }
      ARCH::write_object_image(ARCH::EMPTY_IMAGE, core);
      programmed_id[core] = kNone;
    } else {
    const auto acquire = [](const uint32_t &word) { return load(word); };
    object_bounds_detail::ensure_window(
        id, programmed_id[core], programmed_version[core], image, version, acquire, acquire,
        [core](const image_type &next) { ARCH::write_object_image(next, core); });
    }
  }

public:

  // 保護レジスタを別の手段で書いた (消した) 後に呼ぶ。
  static void invalidate(uint32_t core) {
    if constexpr (CORES == 1) programmed_one.id = kNone;
    else programmed_id[core] = kNone;
  }

  // ---- object ごとの U 側入口 (HAS_OBJECT_USER_ENTRY の構成だけが使う) ----
  // id < N だけを登録できるので別名の衝突は起きない。未登録の行は ARCH::DEFAULT_USER_ENTRY。
  // 登録は特権の setup だけが、そのオブジェクトの走る前に行う (1 語の書込みだけ)。
  // 2 コアの構成の実体 (1 コアは one_core の中)。
  // 変数 template: 入口を持たない arch では実体化しない。
  template <class A = ARCH>
  static inline object_bounds_detail::entry_array<kEntrySlots> user_entry =
      object_bounds_detail::filled_entries<kEntrySlots>(A::DEFAULT_USER_ENTRY);

  // entry == 0 で既定へ戻す。code の範囲を持つ構成では、登録済みの code の内側だけを受け付ける
  // (set が入口を既定へ戻すので、登録し直したら入口も登録し直す)。
  static bool set_user_entry(uint32_t id, uintptr_t entry) {
    static_assert(ARCH::HAS_OBJECT_USER_ENTRY);
    if (id >= N) return false;
    if constexpr (ARCH::HAS_OBJECT_CODE_RANGE) {
      // 取り消した行は code が 0..0 なので、どの入口も外れる。
      const uint32_t seen = load(version_of(id));
      if (entry != 0 && (seen == 0 || (seen & 1u) || entry < bounds[id].code.base ||
                         entry >= bounds[id].code.limit))
        return false;
    }
    entry_ref(id) = entry == 0 ? ARCH::DEFAULT_USER_ENTRY : reinterpret_cast<void (*)()>(entry);
    return true;
  }
  [[gnu::always_inline]] static inline uintptr_t user_entry_of(uint32_t id) {
    static_assert(ARCH::HAS_OBJECT_USER_ENTRY);
    return reinterpret_cast<uintptr_t>(entry_ref(id & (kEntrySlots - 1u)));
  }

private:
  // 1 コアの構成の速い経路が読む列は 1 つの塊に置く: 番地を 1 回作れば 3 列を引ける
  // (別々の変数だと RV32 では列ごとに上位番地を作り直す)。2 コアの構成は列ごとの配列のまま。
  struct one_core_rows {
    uint32_t version[N];
    void (*entry[kEntrySlots])();
    image_type image[N];
  };
  template <class A>
  static constexpr one_core_rows initial_rows() {
    one_core_rows rows{};
    if constexpr (A::HAS_OBJECT_USER_ENTRY) {
      for (auto &entry : rows.entry) entry = A::DEFAULT_USER_ENTRY;
    }
    return rows;
  }
  // 1 コアの「いま張ってある object と版」。2 語を 1 つに置き、番地を 1 回で引く。
  struct programmed_row {
    uint32_t id = kNone;
    uint32_t version = 0;
  };
  static inline programmed_row programmed_one{};
  // 変数 template: 使うとき (1 コア) だけ定義が出る。
  template <class A = ARCH>
  static inline one_core_rows one_core = initial_rows<A>();

  [[gnu::always_inline]] static inline image_type &image_ref(uint32_t id) {
    if constexpr (CORES == 1) return one_core<>.image[id];
    else if constexpr (two_faces())
      return faces<>[id][__atomic_load_n(&current<>[id], __ATOMIC_ACQUIRE)];
    else return image[id];
  }
  [[gnu::always_inline]] static inline auto &entry_ref(uint32_t id) {
    if constexpr (CORES == 1) return one_core<>.entry[id];
    else return user_entry<>.value[id];
  }

  [[gnu::always_inline]] static inline uint32_t load(const uint32_t &word) {
    if constexpr (CORES == 1) {
      // 他コアがいないので順序はコンパイラの並べ替えだけを止める。
      const uint32_t value = __atomic_load_n(&word, __ATOMIC_RELAXED);
      __atomic_signal_fence(__ATOMIC_ACQUIRE);
      return value;
    } else {
      return ARCH::load_acquire32(const_cast<volatile uint32_t *>(&word));
    }
  }
  static void load_range(const address_range &from, address_range &to) {
    to.base = __atomic_load_n(&from.base, __ATOMIC_ACQUIRE);
    to.limit = __atomic_load_n(&from.limit, __ATOMIC_ACQUIRE);
  }
  static void store_range(address_range &to, const address_range &from) {
    __atomic_store_n(&to.base, from.base, __ATOMIC_RELEASE);
    __atomic_store_n(&to.limit, from.limit, __ATOMIC_RELEASE);
  }
  static bounds_error publish(uint32_t id, const object_bounds &value, const image_type &next) {
    volatile uint32_t *const seq = &version_of(id);
    const uint32_t before = ARCH::load_acquire32(seq);
    if (before & 1u) return bounds_error::BUSY;
    if (before >= UINT32_MAX - 1u) return bounds_error::EXHAUSTED;
    if (!ARCH::cas32(seq, before, before + 1u)) return bounds_error::BUSY;
    object_bounds &row = bounds[id];
    store_range(row.code, value.code);
    store_range(row.data, value.data);
    store_range(row.mmio, value.mmio);
    ARCH::store_release32(&row.attributes, value.attributes);
    if constexpr (two_faces()) {
      const uint8_t back = current<>[id] ^ 1u;
      faces<>[id][back] = next;
      // release: 対は image_ref の acquire。新しい番号を見たコアは中身も見る。
      __atomic_store_n(&current<>[id], back, __ATOMIC_RELEASE);
      advance_window_epoch();
    } else {
      image_type &out = image_ref(id);
      if constexpr (CORES == 1) {
        // image の形は arch が決める。読み手は版が偶数のときだけ読み、並走もしない。
        out = next;
      } else {
        ARCH::store_release32(&out.data.rbar, next.data.rbar);
        ARCH::store_release32(&out.data.rlar, next.data.rlar);
        ARCH::store_release32(&out.mmio.rbar, next.mmio.rbar);
        ARCH::store_release32(&out.mmio.rlar, next.mmio.rlar);
      }
    }
    if constexpr (ARCH::HAS_OBJECT_USER_ENTRY) {
      if constexpr (ARCH::HAS_OBJECT_CODE_RANGE)
        entry_ref(id) = ARCH::DEFAULT_USER_ENTRY;
    }
    // 旧面を読んでいるコアが抜け、走っている object の窓も書き直されるまで待つ。版は奇数のまま
    // なので、待つ間の次の書き手は BUSY になり、旧面を書けない。
    if constexpr (two_faces())
      ARCH::object_image_quiesce();
    ARCH::store_release32(seq, before + 2u); // 公開点
    return bounds_error::OK;
  }
};

// data 範囲だけを登録する (selftest の口)。範囲の表を持たない構成 (保護なし、code の範囲も要る構成)
// では何もせず false。
template <class A>
inline bool register_data_bounds(uint32_t id, uintptr_t base, uintptr_t limit) {
  if constexpr (A::HAS_OBJECT_PROTECTION && !A::HAS_OBJECT_CODE_RANGE) {
    object_bounds value{};
    value.data = {base, limit};
    return A::bounds_table::set(id, value) == bounds_error::OK;
  } else {
    (void)id;
    (void)base;
    (void)limit;
    return false;
  }
}

} // namespace shizuku

#endif // SHIZUKU_OBJECT_BOUNDS_HPP
