# RFC-0058：动画状态机

- 状态：Accepted（架构师，2026-12-29；审的时候补了 §4.1、§5 的几条，§14 是当时的问题和答案）
- 任务：`T6-PAR-10`（负责人 2026-12-29 确认留在 1.0，并进大段一）
- 模块：`Lunivect::UI`（状态机本身，`include/lunivect/ui_machine.h`）、`Lunivect::Layout`（写在布局里）、`Inspect`（看当前状态）
- 依赖：`RFC-0010`（曲线、弹簧、关键帧）、`RFC-0011` §4.3、§4.4、§8（值的层次、动画层、样式过渡）、`RFC-0044`（组件参数）、`RFC-0046`（入场、退场、移动）
- 兑现：`RFC-0029` OQ-5（#70）

## 1. 现在差在哪里

现在有四样东西：样式里按悬停、按下这些交互状态换值，带过渡；`lnv_node_animate`、`lnv_node_animate_to`；入场、退场、移动、共享元素；`LnvStoryboard`。缺的是一样：**“现在是哪一种情况”由应用的数据决定时，把几个节点一起换过去**。

下面七个例子，今天的行数是照现在的接口写出来、编译过再数的，只算让东西动的那部分，另有 41 行七个例子公用的小函数。右边是用 §7 的写法写同样的事，用现在的布局解析器读过，也是数出来的。

| 例子 | 今天怎么做 | 今天 | 以后 | 今天做不到、容易错的 |
|---|---|---|---|---|
| ① 播放按钮：暂停、播放、加载、出错 | C：每次状态变了，给四个图标各开淡入淡出和缩放 | 31 行 | 17 行 | “加载不到 150 毫秒就不显示转圈”要一个定时器，应用没有，只能拿一段什么都不动的动画当定时器用；中途换状态时忘了取消它，转圈会在播放时冒出来 |
| ② 下拉刷新 | C：五个状态的 `switch`，跟手时改本地值，松手时开弹簧 | 61 行 | 19 行 | 松手时弹簧从静止开始，手指的速度丢了；回弹到一半又被抓住，会跳到手指那里 |
| ③ 可展开的卡片 | `moveMotion` 管外框的大小；C 管里面的淡入、箭头和“收完再藏起来” | 25 行 | 10 行 | 收起来时要等淡出完才能设 `collapsed`；这时又展开的话，回调里要再查一遍，否则内容消失 |
| ④ 拖动时抬起、落下 | 样式：`Panel.card` 和 `Panel.card:dragged` 两条规则，带过渡 | 8 行 | 不用改 | 没有。**不需要状态机** |
| ⑤ 点赞：点亮时弹一下带一圈光，取消时只淡出 | C：两个方向各写一套 | 15 行 | 8 行 | 打开页面时已经点过赞的也会弹一下，除非另外传一个“马上到位”；列表的行换了内容时同样 |
| ⑥ 提交按钮：发送、成功停 1.2 秒、失败抖一下 | C：四个状态，两个“放完以后”的回调 | 24 行 | 16 行 | 同①的定时器；连着失败两次时，前一次的回调会把第二次的结果冲掉 |
| ⑦ 会动的角色：呼吸一直循环，说话时嘴动，招一次手再回来 | C：每个状态停掉旧的关键帧、开新的 | 18 行 | 14 行 | 换动作时从新的第一个关键帧开始，跳一下；现在的接口没有办法接上 |

七个里有五个还踩同一个坑：`lnv_node_animate_to` 放完就回到本地值，所以要再设一次本地值，而且**必须写在它后面**。写在前面，动画的起点就成了终点，什么都不动，也不报错。

布局文件里今天能写的只有④。绑定的值变了是直接换，不过渡（`RFC-0011` §8），换样式类也不过渡。

## 2. 做什么，不做什么

| | 做 | 用在哪个例子 |
|---|---|---|
| 状态 | 有名字，一次在一个里。每个状态说几个节点的几个属性是什么值；没说到的属性是它自己的值 | 全部 |
| 转换 | 从哪到哪，条件，时长和曲线，或者弹簧，或者延迟；可以给单个属性另写 | 全部；单个属性：①③ |
| 条件 | 布尔和数（布局里是绑定表达式）；一次性的触发；节点自己的交互状态；在状态里待了多久 | ①②③⑤；②⑥⑦；④那种和别的合用时；②⑥ |
| 跟着数据走的值 | 状态里的值可以是一个输入，输入变了就跟着变 | ② |
| 进状态时放一段关键帧 | 放一次或一直循环；“放完了”可以当条件 | ①⑤⑥⑦ |
| 事件 | 每走一条转换发一次，写着从哪、到哪 | ② |

**不做**，每样都有替代：

| Qt、Rive 里有的 | 为什么不做 | 用什么代替 |
|---|---|---|
| 层次状态（状态里套状态） | 好处是一组状态共用一条转换。七个例子里没有要套第二层的 | `from = { "a", "b" }` 列几个；不写 `from` 就是任何状态 |
| 并行状态（一个状态机同时在几个状态里） | 例子里互不相干的两件事都在不同的节点上 | 两个节点各有一个状态机。它们不能管同一个节点的同一个属性，编译时就报 |
| 历史状态（回到上次离开的地方） | 例子里“回到哪”都由数据决定，不由来路决定 | 多写一条带条件的转换 |
| 转换放完时的事件 | 只有“放完再做下一步”用得到 | `after = "played"` 去下一个状态，那个状态的进入事件就是它 |
| 自己转到自己 | 没有例子 | 中间经过另一个状态 |
| 混合树（按一个数在几段动画之间混） | 是三维角色的事，`Scene3D` 有自己的动画 | — |

## 3. 怎么走

一次 `lnv_ui_update` 里，每个有事情的状态机按下面的次序走一遍。有事情指：输入变了、触发了、叫了 `go`、节点的交互状态变了、有一条 `after` 到点了。没有就根本不看它。这一步在输入事件和绑定之后、算样式之前。

1. 叫过 `lnv_node_machine_go`：先去那个状态。
2. 触发按发生的先后一个一个来。对每一个：从上到下找第一条写着这个触发、别的条件也成立的转换，走过去；没有就忘掉它，不留到以后。然后做第 3 步，再看下一个触发。
3. 从上到下看没有写触发的转换，**第一条成立的说了算**：去它的 `to`；`to` 就是现在的状态时留在原地，后面的不看。去了以后从头再看，直到留在原地或者一条都不成立。

由此写死的几件事：

- 几个条件同时成立：写在前面的赢。
- 一帧里来了两个触发，和分在两帧里来，走到的状态和发的事件一样（中间没有改输入，也没有碰到下面的上限）。
- 条件一直成立：不会反复进同一个状态。
- 一帧里能连走几步。中间的状态不显示，但事件照发，次序是走过的次序。属性从屏幕上现在的样子直接去最后一个状态，用最后一步的时长和曲线。
- 输入在两次更新之间变了几次，只看最后的值。每次都要算数的事用触发。
- **一次更新最多走 8 步。** 第 9 步不走，停在第 8 步到的那个状态，记一条错误日志，写明节点和最后两个状态，然后不再看这个状态机，也不为它重画，直到它又有事情。所以条件写错了会停住，不会卡死，也不会一直耗电。同一个状态机从停住到恢复正常（有一次更新没有走满）之间只写一次：输入每帧都变时，日志不会每帧一条。
- 一开始就在 `initial` 里，不算走过来的，不发事件；第一次更新按条件从那里走出去的照发。
- 状态机之间不分先后：它们只看输入、时间和这次更新处理完事件以后的交互状态，看不到对方这次走到了哪。事件等所有状态机都走完了再发，按节点得到状态机的先后。处理函数里改了输入，下一次更新才看。
- 时间都用这一帧的 `LnvUiFrameInfo.time_ns`。`after` 从进入状态的那次更新算起；窗口最小化了十秒，回来只走到点的那一条，下一个状态的时间从现在算起。同样的事件、同样的时间，结果逐位相同。

写法上的一句话建议，指南里也要写：**按数据决定的，只写 `to`，按重要程度排；按经过决定的，把 `from` 写上。**

## 4. 动起来

### 4.1 属性显示什么

一个属性在状态里的**目标**，是正在放的关键帧的值，没有就是状态写的值，状态没写就是它自己的值（本地值、绑定、样式那几层算出来的）。目标可以自己在动：跟着手指的输入、一直循环的关键帧、正在变的样式。

屏幕上的值 = 目标 + 差。换状态的那一刻，差 = 现在显示的值 − 新的目标，所以**不会跳**。“现在显示的值”是**上一次更新**显示的那个：松手的那次更新里，应用常常同时把 `distance` 设回 0，起点仍然是手指放开时的位置。然后差按这次转换的时长和曲线、或者弹簧，变成 0。目标在动时这样也对：抓住正在回弹的列表，它平滑地追上手指。

- **目标没有变的属性不重新开始。** 一个属性在新旧两个状态里的目标是同一个来源（一样的常数、同一个输入、或者两边都没有写），而且两边都没有在放它的关键帧：它照原来的时间表走完，差、计时、还没等完的延迟都不动。所以状态换得再密，一个早就该到位的属性也会准时到。一次更新走了几步时，比的是开头和最后的两个状态。
- 从静止开始：差 = 差₀ × (1 − 曲线(t / T))，和 `lnv_node_animate_to` 的样子完全一样。
- **打断**（这个属性正在动）：速度也接着走。弹簧用 `lnv_spring_eval`，初速度就是现在的速度。曲线换成 s = t / T 的三次式：差₀ × (1 − 3s² + 2s³) + v·T·s·(1 − s)²。开头的值和速度都接得上，结尾正好是 0，速度也是 0。|v·T| 最多取这次和被打断的那次里长的一段路的 3 倍。
  九条预设曲线，在每个时刻原路掉头，算出来是这样：

  | 曲线 | 开头的速度至少留下 | 越过原来的终点 |
  |---|---|---|
  | `ease`、`easeOut`、`easeInOut` | 全部 | 不会（0.1 % 以内） |
  | `linear`、`accelerate`、`easeIn` | 全部 | 最多 5 %、9 %、12 %：它们到终点时还有速度，快到时掉头要先冲出去一点 |
  | `standard` | 74 % | 不会 |
  | `decelerate` | 65 % | 不会 |
  | `emphasized` | 22 %，只在刚起步那一下 | 不会；不限 3 倍的话是 105 % |
- 冲出去的值（曲线打断时和弹簧都会）：不透明度、颜色、大小、圆角、边距截到能用的范围，位移、旋转、缩放不截。
- **速度**从哪里来：
  - 状态机自己在动的（曲线、弹簧、关键帧）：从公式算，不拿两帧相减。
  - 跟着输入的数、长度、点、大小：看输入最近 100 毫秒走了多远，窗口和间隔同触摸滚动，用的是同一份代码。不能只看最近两次更新：鼠标 125 Hz、屏幕 144 Hz 时，每七八帧就有一帧没有新位置，正好在那一帧松手，速度就成了 0。样本挂在输入上，只有被这类属性跟着的输入才有，属性不变大。停住 34 毫秒以上就算停过一下，速度开始变小；停住 100 毫秒是 0。
  - 两样都在动（刚抓住还在回弹的列表）：加起来。从样式过渡手里接过来的、下层的值自己在动的：0，只接值。
  - 本来不动、开始跟一个已经在动的输入：弹簧从静止开始追；曲线没有这个余地，它的形状是相对于输入的。
- 正在动的属性被打断时，新的一段从上一次更新的时刻算起，所以画面不会停一帧；本来不动的、和离上一次更新超过 100 毫秒的，从这次更新算起。
- 写了延迟而属性正在动：不等，马上开始。还在等延迟的不算在动。
- 关键帧还没开始（`offset` 没到）：目标是第一帧。放完：目标从最后一帧变成状态写的值，两者不同时用进来时的那个时长过去，不跳。这一段从**最后一帧**、在**放完的那一刻**、以**静止**开始，也不再等延迟；不能从上一张画面的值带着速度走，否则掉了一大帧时会停在半路，再慢慢滑回来。放完以后才换状态的，下一段也从最后一帧开始。
- 输入变了而状态没变：直接跟着，不加动画。

### 4.2 怎么算差

数、长度（两边都是 DP 或 PX）、边距、圆角、大小、点、颜色（OKLab 里算）、变换（拆成平移、旋转、缩放、倾斜）逐个分量算，和 `lnv_node_animate` 能动的种类相同。阴影和滤镜按 `RFC-0029` §6.4.5 一层对一层地混，只有进度，没有速度。

不能动的（文字、枚举、百分比和 `fill` 之间）在转换开始时直接换。例外是 `visibility`，和 CSS 一样：变成看得见，在开始时换；**变成看不见，等这个节点上别的属性的差都走到 0 再换**；一直循环的关键帧不算，否则永远等不到。例子③的“收完再藏起来”就是它。

高度从 0 到“内容多高就多高”动不了，因为 `wrap` 不是一个数。继续用 `moveMotion`，它本来就管这个，例子③两样一起用。

### 4.3 看不见的时候

节点没有显示（没有位置、祖先不可见）时，状态照走、事件照发，值马上到位。第一次有了位置也是马上到位：打开页面时已经点过赞的不会弹。`lnv_node_set_machine` 当场就放上 `initial` 的值，不等下一次更新。凡是马上到位的时候，放一次的关键帧不放，一直循环的从头放。看不见的节点，一直循环的关键帧不走，也不要新的一帧；看得见了再接着走。

`ListView`、`TableView`、`TreeView` 的行换了内容，框架替布局模板里的状态机叫一次 `lnv_node_machine_settle`：换行走的是 `lnv_layout_instance_set_model`，它在新数据都写进去以后叫，所以自己写虚拟列表的也不用管。`Repeat` 只是移动已有的行，不叫。用 C 写委托的自己在 `bind` 末尾叫。所以滚动时不会一路闪过去。

## 5. 几样东西管同一个属性

和现在的层次一致，只在动画层下面加一层：

| 从高到低 | 说明 |
|---|---|
| 动画层：`lnv_node_animate` | 应用明说要动，盖过一切。和今天盖过样式过渡一样（KI-1261）。它放完或销毁以后，露出下面的状态机的值，不是本地值 |
| **状态机** | 现在的状态写了这个属性，或者它还没有走到位 |
| 本地值、绑定 | 后写的生效。状态机盖着时照样存下来，状态不写这个属性了就露出来 |
| 样式的三层、继承、默认 | 不变 |

- **样式过渡**：状态机盖着的属性，下面的样式怎么变都看不见，也不开过渡。所以在状态里写了 `background`，这个节点就没有悬停的变色了；想两样都有，把状态的颜色写到另一个节点上。换状态的时候，正在跑的样式过渡被接过去。
- **故事板**：`LnvTimeline` 自己不碰节点，值是应用在回调里用 `lnv_node_set` 写的，就是本地值，在状态机下面。
- **入场、退场、`moveMotion`、共享元素**：它们改的是画在哪里、多透明，不改属性，和状态机各管各的，画的时候叠在一起。
- **两个状态机**：同一个节点的同一个属性只能归一个。布局里编译时报错；C 里 `lnv_node_set_machine`、布局里 `lnv_layout_instantiate` 当场能发现的返回 `LNV_ERR_ALREADY_EXISTS`。撞在一起的目标是后来才出现的（`when` 后来才成立，或者撞在组件的边界两边，编译时看不出来）：先接上这个属性的那个状态机继续管（通常是跟着节点一起出现的、里面的那个），后来的不接这一个属性，别的照常。建好以后才发生的（`when` 后来成立、热重载）只写一条错误日志：哪两个状态机（用它们节点的名字）、哪个节点的哪个属性。
- **控件自己会改的属性**（`Slider.value`、`CheckBox.checked`、输入框的 `text`）：状态里不能写，写了用户就改不动了，报错时说明原因。元数据里没有“控件自己会改”这一项，所以是一份按控件写的名单（`lnv_uima_is_the_users_`），布局编译用同一份；`ProgressBar.value`、`Button.text` 这种控件自己不改的可以写。
- **值的类型**和 `lnv_node_set` 一样，不另外转换；例外是输入里的 Float 可以给 Length（按 DP），而且截到属性的范围里，不报错：手指拖出去很远不是错误。别的类型的输入，设的时候就按用它的属性检查。

`lnv_node_value_source` 多一个返回值 `LNV_SOURCE_MACHINE 8u`。编号在后面，次序看上表。

## 6. 减少动画

系统要求减少动画时，和样式过渡、入场退场一样（`RFC-0046` §7）：颜色、画刷、不透明度照常变，最多 150 毫秒（弹簧换成 150 毫秒的 `standard`），写了的延迟照等，因为“不到 150 毫秒不显示转圈”不是动画。其余的属性直接到终点，不等延迟。关键帧不放：放一次的算放完，一直循环的停在状态写的值。事件照发，次序不变；写了多少毫秒的 `after` 照等，“发送成功停 1.2 秒”是给人看字的。`after = "played"` 马上成立。

**写了 `essential` 的关键帧照放**（`LnvMachineTrack::essential`，布局里 `play` 的一项写 `essential = true`；2026-12-30 改）：和平时一样，包括循环。转圈在说“还在做”，停住就成了“死了”；原来一律不放，负责人看演示时就以为卡住了。只有写的人知道哪一段是在说事情，所以由他写明，默认不放。

- 从状态的值走到第一帧的那一段是另一个动作，不是不透明度和颜色的就直接到第一帧。
- `after = "played"` 只等写了 `essential` 的那几条。
- 开着时切换：这样的关键帧接着放，不从头来；别的停下，或者从头放起。`after = "played"` 按切换后的算法从进状态时算起。

## 7. 写在布局里

任何节点多一个通用字段 `machine`，和 `style`、`when` 一样是保留的名字。

### 7.1 播放按钮

```lua
{ Component; name = "PlayButton"; params = { status = "String" };
  { Button; onClick = "togglePlay";
    { Stack; width = 32; height = 32;
      { Icon; id = "play"; iconName = "play"; opacity = 0; scale = 0.6; };
      { Icon; id = "pause"; iconName = "pause"; opacity = 0; scale = 0.6; };
      { Icon; id = "error"; iconName = "warning"; opacity = 0; };
      { ProgressBar; id = "ring"; indeterminate = true; opacity = 0; };
    };
    machine = {
      initial = "paused";
      states = {
        paused  = { ["play.opacity"] = 1; ["play.scale"] = 1; };
        playing = { ["pause.opacity"] = 1; ["pause.scale"] = 1; };
        loading = { ["ring.opacity"] = 1; };
        error   = { ["error.opacity"] = 1;
                    play = { { ["error.translateX"] = { 0, -6, 6, -4, 4, 0 }; duration = 400; }; }; };
      };
      transitions = {
        { to = "error"; when = bind "param.status == 'error'"; };
        { to = "loading"; when = bind "param.status == 'loading'"; };
        { to = "playing"; when = bind "param.status == 'playing'"; };
        { to = "paused"; };
      };
      timing = { duration = 160; easing = "easeOut"; ["ring.opacity"] = { delay = 150; duration = 160; }; };
    };
  };
};
```

基础的样子（四个图标都看不见）写在节点上，每个状态只写自己和它不同的地方。

### 7.2 下拉刷新

```lua
{ Component; name = "PullToRefresh";
  { Stack;
    { Row; mainAlign = "center"; height = 56;
      { Icon; id = "arrow"; iconName = "chevron-down"; opacity = 0; };
      { ProgressBar; id = "ring"; indeterminate = true; width = 40; opacity = 0; };
      { Icon; id = "tick"; iconName = "check"; opacity = 0; };
    };
    { Column; id = "list"; { Slot; }; };
    machine = {
      initial = "rest";
      states = {
        rest    = {};
        pulling = { ["list.translateY"] = bind "pull.distance"; ["arrow.opacity"] = 1; };
        armed   = { ["list.translateY"] = bind "pull.distance"; ["arrow.opacity"] = 1; ["arrow.rotate"] = 180; };
        busy    = { ["list.translateY"] = 56; ["ring.opacity"] = 1; onEnter = "refresh"; };
        done    = { ["list.translateY"] = 56; ["tick.opacity"] = 1; };
      };
      transitions = {
        { from = { "rest", "pulling" }; to = "armed"; when = bind "pull.held and pull.distance > 64"; };
        { from = { "rest", "armed" }; to = "pulling"; when = bind "pull.held and pull.distance <= 64"; };
        { from = "armed"; to = "busy"; when = bind "not pull.held"; };
        { from = "pulling"; to = "rest"; when = bind "not pull.held"; };
        { from = "busy"; to = "done"; on = "refreshed"; };
        { from = "done"; to = "rest"; after = 600; };
      };
      timing = { duration = 200; ["list.translateY"] = { spring = { ratio = 0.9; stiffness = 320; }; }; };
    };
  };
};
```

应用给模型里的 `pull.distance`、`pull.held` 写值，登记处理函数 `refresh`，刷新完叫 `lnv_node_machine_fire(ui, node, "refreshed")`。

### 7.3 字段

| 字段 | 意思 |
|---|---|
| `initial` | 从哪个状态开始。不写是 `states` 里的第一个 |
| `states` | 名字 = 表。表里带点的键是 `["id.属性"] = 值`，值和写在节点上时一样，也能用 `bind`、`param`、`theme`、`tr`。节点自己写 `["self.属性"]`。`id` 在同一个组件里、这个节点下面 |
| 状态里的 `onEnter`、`onLeave` | 处理函数的名字，或 `cmd "…"`。参数是 `LnvMachineChangedEventArgs` |
| 状态里的 `play` | 关键帧的列表。每项：`["id.属性"] = { 值, 值, … }` 平均分，或 `{ { at = 0, value = … }, … }`；`duration` 必填；`delay`、`easing`（每两帧之间）；`times = 3` 或 `loop = true`；`essential = true`：减少动画时也放（§6） |
| `transitions` | 列表，从上到下看。`to` 必填；`from` 是一个名字或几个 |
| 转换的条件 | `when` 是 `bind`、`param` 或布尔；`on = "名字"` 是触发；`is = ":pressed:hover"` 是节点自己的交互状态，写法同样式的选择器；`after` 是毫秒，或 `"played"`：这个状态的关键帧放完了，一直循环的不算，没有要等的就马上成立。写了的都要成立 |
| 转换的时间 | `duration`、`easing`、`delay`、`spring = { ratio = 0.9; stiffness = 320 }`；单个属性 `["id.属性"] = { … }` |
| `timing` | 所有转换默认的时间，写法同上。不写是 200 毫秒、`standard` |

单个属性的时间从近到远找：这条转换里的这个属性、`timing` 里的这个属性、这条转换、`timing`。只写了一部分的（比如只有 `delay`），其余从外一层拿：转换里的属性 ← 这条转换 ← `timing` ← 200 毫秒 `standard`；`timing` 里的属性 ← `timing`。

写的时候定下来的几条：

- `["id.属性"]` 的 `id` 到第一个点为止，所以带点的 `id` 不能被状态机用；同名的 `id` 取第一个。`self` 就是节点自己，节点自己的 `id` 不能当目标。
- 关键帧只能是常数，一项只写一个属性；有一个写了 `at` 就都要写，从 0 走到 1。`times` 是 1 到 1000000。
- `spring` 和 `duration`、`easing` 不能同时写。
- `when` 不能是双向绑定；`when = false` 的转换只有 `lnv_node_machine_go` 走得到。
- 状态名、触发名 1 到 128 字节，不以 `#` 开头。`nil` 不是状态的值：不想写就不写。
- `initial` 的 `onEnter` 一开始不触发：没有“进入”这回事。
- `theme` 的值和写在节点上时一样，建的时候求一次；换了主题要重新应用布局。
- 组件的调用上不能写 `machine`，写在组件里面的根节点上。
- 应用用 `lnv_node_set_machine` 给这个节点换上自己的状态机以后，布局里的那个就放手，绑定不再往里写。
- 这个界面不认识的属性或值（控件没有登记、应用的属性没有注册），`lnv_layout_instantiate` 返回错误，不跳过：少一个目标的状态机看上去就是坏的。

程序里要先叫一次，在载入第一个带 `machine` 的布局之前（2026-12-30 改：原来是 `lnv_ui_enable_machines`，它只管界面那一半，读布局的程序不用状态机也带着另一半）：

```c
/* layout.h */
LNV_API LnvResult lnv_layout_enable_machines(LnvUi *ui);          /* 文本的和编译好的布局 */
LNV_API LnvResult lnv_layout_enable_machines_binary(LnvUi *ui);   /* 只有编译好的：不带检查文本的那一半，小约 125 KB */
```

- 没有叫就载入带 `machine` 的布局：文本给 `LNVL3015`（错误，在 `machine` 那一行），`.lnvlb` 返回 `LNV_ERR_PRECONDITION`，诊断和 `lnv_context_last_error` 里都写着要叫哪个函数、在载入之前叫。不跳过：状态机没有跑的播放按钮是一片空白。
- 每个 `LnvUi` 各叫一次。别的界面叫过、这个没有，载入会成功，`lnv_layout_instantiate` 返回 `LNV_ERR_PRECONDITION`，错误里写明是这个界面。
- C 里的 `lnv_node_set_machine` 自己会打开，不用叫。
- 怎么接上：载入函数只有 `LnvContext`，所以布局库里有一个原子指针 `lnv_layout_machine_ops_`，指向一张常量函数表（检查、解码、放上、换掉、拿走、到位）。它只表示“这些代码在程序里”，设上以后只会变多。只有上面两个函数引用这两张表，所以不叫的程序里没有它们。分成两个，是因为检查文本里的 `machine` 要用检查器的其余部分，只读 `.lnvlb` 的程序本来没有；放在一张表里它会多带 126 KB。
- `layoutc`、语言服务、模糊测试直接用 `lnvl_sema_analyze`、`lnvl_binary_decode`，总是认得 `machine`。

热重载：新的描述里有同名的状态就留在那里，没有就回到 `initial`，都是马上到位。

### 7.4 编译时查出来的

| 编号 | 级别 | 什么 |
|---|---|---|
| `LNVL3006` | 错误 | 同一张表里同一个字段写了两次（原来只查节点的属性） |
| `LNVL3011` | 错误 | `from`、`to`、`initial` 里没有这个状态，附最像的名字；`from` 和 `to` 相同；状态重名 |
| `LNVL3012` | 错误 | 键不是 `id.属性`；下面没有这个 `id`；给没有一个状态写到的属性写了时间。属性不存在、值不对用现有的 `LNVL3002`、`LNVL3003`、`LNVL3004` |
| `LNVL3013` | 错误 | 永远轮不到：前面有一条同一个 `from`（或不写 `from`）又没有任何条件的。没有条件的转换绕成一圈 |
| `LNVL3014` | 错误 | 同一个组件里两个状态机写了同一个节点的同一个属性 |
| `LNVL3015` | 错误 | 只在运行时：程序没有叫 `lnv_layout_enable_machines`。`layoutc` 和编辑器里不会有 |
| `LNVL6008` | 警告 | 走不到的状态：从 `initial` 出发，沿着转换到不了 |
| `LNVL6009` | 提示 | 到得了、却一条出口都没有的状态 |
| `LNVL6010` | 警告 | a 到 b 和 b 到 a 的 `when` 写得一模一样，都没有别的条件：成立时会来回跳，靠 8 步的上限停下 |
| `LNVL6011` | 警告 | 会动的是 `width`、`height`、`padding` 这类每帧都要重新排版的属性：建议 `scale` 或 `moveMotion`。真的要它一下子到位，写 `duration = 0` 就不再提醒 |
| `LNVL6012` | 警告 | 给动不了的属性写了时间 |

语言服务照这些表补全字段、状态名、`id.属性`，能从 `to` 跳到状态、从 `["id.属性"]` 跳到节点，给 `id` 改名时一起改。`.lnvlb` 多一段 `MACH`，标为必需：老的运行时遇到它会拒绝，而不是显示一片空白。加载时和别的段一样逐项查范围。

## 8. C 接口

```c
typedef struct LnvMachine LnvMachine;    /* a description: never changes, counted, for any number of nodes */

#define LNV_MACHINE_MAX_STATES 64u
#define LNV_MACHINE_MAX_TRANSITIONS 256u
#define LNV_MACHINE_MAX_INPUTS 64u
#define LNV_MACHINE_MAX_PARTS 1024u      /* setters, tracks and timings of properties, all together */
#define LNV_MACHINE_MAX_TESTS 4u         /* of one transition */
#define LNV_MACHINE_MAX_HOPS 8u          /* transitions in one update */
#define LNV_MACHINE_MAX_FIRED 16u        /* triggers that wait for the next update */
#define LNV_MACHINE_AFTER_TRACKS (-1LL)  /* LnvMachineTransition::after_ns: when the tracks of `from` are over */
#define LNV_MACHINE_ONLY_GO (-2LL)       /* the same: only lnv_node_machine_go takes it, for its timing */

/* What the application tells the machine. */
typedef struct LnvMachineInput {
    const char *name;
    LnvValue initial;                    /* gives the type: Bool and Float for conditions, any type for setters */
    bool trigger;                        /* lnv_node_machine_fire sets it for one transition; `initial` is not looked at */
} LnvMachineInput;

/* While the state is there, `property` of `target` has this value. */
typedef struct LnvMachineSetter {
    const char *target;                  /* id below the node, as for lnv_ui_find ("row/icon"); NULL = the node itself */
    const char *property;
    LnvValue value;                      /* if `input` is NULL */
    const char *input;                   /* the value of this input, whenever it changes; a Float also for a Length, in DIP */
} LnvMachineSetter;

/* Keyframes that play from the start each time the state is entered; afterwards the property has the value of the setter, or
 * its own. */
typedef struct LnvMachineTrack {
    const char *target;
    const char *property;
    const LnvKeyframe *keyframes;        /* 2 to LNV_ANIM_MAX_KEYFRAMES, copied */
    uint32_t keyframe_count;
    int64_t offset_ns;
    int64_t duration_ns;                 /* of one round, > 0 */
    uint32_t repeat_count;               /* 0 = once; LNV_ANIM_REPEAT_INFINITE = as long as the state is there */
    bool essential;                      /* plays with reduced motion too (section 6) */
} LnvMachineTrack;

typedef struct LnvMachineState {
    const char *name;
    const LnvMachineSetter *setters;
    uint32_t setter_count;
    const LnvMachineTrack *tracks;
    uint32_t track_count;
} LnvMachineState;

typedef struct LnvMachineTiming {
    int64_t delay_ns;
    int64_t duration_ns;                 /* 0 = at once; not looked at with a spring */
    LnvEasing easing;
    bool use_spring;
    LnvSpringParams spring;
} LnvMachineTiming;

typedef struct LnvMachinePropertyTiming {
    const char *target;
    const char *property;
    LnvMachineTiming timing;
} LnvMachinePropertyTiming;

typedef uint32_t LnvMachineOp;
#define LNV_MACHINE_EQ 0u
#define LNV_MACHINE_NE 1u
#define LNV_MACHINE_LT 2u
#define LNV_MACHINE_LE 3u
#define LNV_MACHINE_GT 4u
#define LNV_MACHINE_GE 5u

typedef struct LnvMachineTest {
    const char *input;                   /* Bool (0 or 1, EQ and NE only) or Float */
    LnvMachineOp op;
    float number;
} LnvMachineTest;

/* Everything that is given here must be true. Without any of it the transition is always possible. */
typedef struct LnvMachineTransition {
    const char *from;                    /* NULL = any state */
    const char *to;
    const char *trigger;                 /* NULL = none */
    LnvStates states;                    /* LNV_STATE_* that the node itself has, 0 = none */
    const LnvMachineTest *tests;
    uint32_t test_count;
    int64_t after_ns;                    /* so long after the state was entered, or one of the two above */
    const LnvMachineTiming *timing;      /* NULL = LnvMachineDesc::timing */
    const LnvMachinePropertyTiming *property_timings;
    uint32_t property_timing_count;
} LnvMachineTransition;

typedef struct LnvMachineDesc {
    uint32_t size;                       /* = sizeof(LnvMachineDesc) */
    const char *initial;                 /* NULL = the first state */
    const LnvMachineState *states;
    uint32_t state_count;
    const LnvMachineTransition *transitions;   /* the first that is possible is taken */
    uint32_t transition_count;
    const LnvMachineInput *inputs;
    uint32_t input_count;
    LnvMachineTiming timing;             /* default 200 ms, LNV_EASE_STANDARD */
    const LnvMachinePropertyTiming *property_timings;   /* for all transitions that do not say otherwise */
    uint32_t property_timing_count;
} LnvMachineDesc;

LNV_INLINE LnvMachineTiming lnv_machine_timing(int64_t duration_ns, LnvEaseKind ease)
{
    LnvMachineTiming t;
    t.delay_ns = 0;
    t.duration_ns = duration_ns;
    t.easing = lnv_easing_preset(ease);
    t.use_spring = false;
    t.spring = lnv_spring_from_ratio(1.0f, 200.0f);
    return t;
}

/* The three usual transitions, to write a list of them. `from` can be NULL. For more than that set the other fields. */
LNV_INLINE LnvMachineTransition lnv_machine_when(const char *from, const char *to, const LnvMachineTest *tests, uint32_t test_count)
{
    LnvMachineTransition t;
    t.from = from;
    t.to = to;
    t.trigger = NULL;
    t.states = 0u;
    t.tests = tests;
    t.test_count = test_count;
    t.after_ns = 0;
    t.timing = NULL;
    t.property_timings = NULL;
    t.property_timing_count = 0u;
    return t;
}

LNV_INLINE LnvMachineTransition lnv_machine_on(const char *from, const char *to, const char *trigger)
{
    LnvMachineTransition t = lnv_machine_when(from, to, NULL, 0u);
    t.trigger = trigger;
    return t;
}

LNV_INLINE LnvMachineTransition lnv_machine_after(const char *from, const char *to, int64_t after_ns)
{
    LnvMachineTransition t = lnv_machine_when(from, to, NULL, 0u);
    t.after_ns = after_ns;
    return t;
}

LNV_INLINE LnvMachineDesc lnv_machine_desc_default(void)
{
    LnvMachineDesc d;
    d.size = (uint32_t)sizeof(LnvMachineDesc);
    d.initial = NULL;
    d.states = NULL;
    d.state_count = 0u;
    d.transitions = NULL;
    d.transition_count = 0u;
    d.inputs = NULL;
    d.input_count = 0u;
    d.timing = lnv_machine_timing(200000000LL, LNV_EASE_STANDARD);
    d.property_timings = NULL;
    d.property_timing_count = 0u;
    return d;
}

/* LNV_UI_EVENT_MACHINE_CHANGED, only the node itself: one for each transition, in the order they were taken. */
typedef struct LnvMachineChangedEventArgs {
    const char *from;                    /* borrowed from the machine */
    const char *to;
    const char *trigger;                 /* the one that was used; NULL = none */
} LnvMachineChangedEventArgs;

/**
 * Check and copy a description. Names of nodes and properties are looked up when a node gets the machine.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (the message says which state or transition: a name that is not there or twice,
 *         from == to, a transition that is behind one that is always possible, a circle of transitions that are always
 *         possible), LNV_ERR_LIMIT_EXCEEDED, LNV_ERR_OUT_OF_MEMORY.
 * @ownership Caller owns 1 reference to `*out_machine`. Copies everything in `desc`.
 * @thread owner thread of `ctx`
 * @stability experimental
 */
LNV_API LnvResult lnv_machine_create(LnvContext *ctx, const LnvMachineDesc *desc, LnvMachine **out_machine);
/** @return None. @ownership Adds a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_machine_retain(LnvMachine *machine);
/** @return None. @ownership Releases a reference; NULL is a no-op. @thread any-thread @stability experimental */
LNV_API void lnv_machine_release(LnvMachine *machine);

/**
 * Give `node` a machine, in the place of the one it has; NULL takes it away, and all properties have their own values again.
 * It begins in the initial state. The next update takes the transitions that are possible and shows the result at once.
 * @return LNV_OK, LNV_ERR_INVALID_ARGUMENT (a property that the class of the target does not have, or a value it cannot have),
 *         LNV_ERR_ALREADY_EXISTS (another machine sets the same property of the same node), LNV_ERR_STALE_HANDLE,
 *         LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY. Nothing has changed after an error.
 * @ownership Retains `machine` until `node` is destroyed or gets another one.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_set_machine(LnvUi *ui, LnvNode node, LnvMachine *machine);

/**
 * Set an input. The machine looks at it in the next update; the same value again does nothing.
 * @return LNV_OK, LNV_ERR_NOT_FOUND (no machine, or no such input), LNV_ERR_INVALID_ARGUMENT (another type, not finite, or a
 *         trigger), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD, LNV_ERR_OUT_OF_MEMORY (a String).
 * @ownership Copies `*value`.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_set(LnvUi *ui, LnvNode node, const char *input, const LnvValue *value);
/** lnv_node_machine_set with a Bool. @return As there. @ownership None. @thread owner-thread @stability experimental */
LNV_API LnvResult lnv_node_machine_set_bool(LnvUi *ui, LnvNode node, const char *input, bool value);
/** lnv_node_machine_set with a Float. @return As there. @ownership None. @thread owner-thread @stability experimental */
LNV_API LnvResult lnv_node_machine_set_number(LnvUi *ui, LnvNode node, const char *input, float value);

/**
 * Fire a trigger. The next update looks for a transition with it, once: if none is possible then, it is forgotten.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_INVALID_ARGUMENT (not a trigger), LNV_ERR_LIMIT_EXCEEDED (LNV_MACHINE_MAX_FIRED wait
 *         already), LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_fire(LnvUi *ui, LnvNode node, const char *trigger);

/**
 * Go to `state` in the next update, whatever the conditions say, with the timing of the first transition from the current state to it
 * (or the one of the description). Then the conditions are looked at as always, so this is for machines without conditions. The
 * last call before the update counts. The current state: nothing happens.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_go(LnvUi *ui, LnvNode node, const char *state);

/**
 * Take the transitions that are possible now, with the inputs as they are, and show the result at once: for a row of a list that
 * shows another item, for pictures and tests. The events come with the next update. Triggers that wait are forgotten.
 * @return LNV_OK, LNV_ERR_NOT_FOUND, LNV_ERR_STALE_HANDLE, LNV_ERR_WRONG_THREAD.
 * @ownership None.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API LnvResult lnv_node_machine_settle(LnvUi *ui, LnvNode node);

/**
 * The name of the state `node` is in, or NULL without a machine.
 * @return Borrowed from the machine: valid as long as `node` has it.
 * @ownership Pure query.
 * @thread owner-thread
 * @stability experimental
 */
LNV_API const char *lnv_node_machine_state(const LnvUi *ui, LnvNode node);
```

布局的运行时只用这些函数：每个不同的 `when` 是一个藏起来的 Bool 输入，每个 `bind` 的值是一个藏起来的输入，绑定变了就设它。写得一样的绑定是同一个输入，所以两个状态都写 `bind "pull.distance"` 时算目标没有变。界面核心里没有第二套求值。

`lnv_ui_find` 找不到的目标不算错：它可能写了 `when`，这会儿不在。节点出现时再接上，值马上到位。

- **目标没了又来**：不管当前状态有没有写它的属性，节点被删掉以后都当成不在，下一个同名的节点出现时重新找（同一帧里删掉又重建也一样）。节点上有一位记着“有状态机认得它”，只有这种节点被删掉、之后又有新节点时才查一遍，平时不花时间。
- **接不了的**（控件没有这个属性、别的状态机先占着）：写一条日志，只有这一个属性不接；对这个节点不再试，等这个名字换成别的节点时重新试。
- **目标不在时也检查**：属性按名字登记，不看节点。`lnv_node_set_machine` 当场检查常数、关键帧和输入的初值，`lnv_node_machine_set` 照样拒绝这个属性不能有的值，布局的 `bind` 走同一条路。节点出现时再查一次输入现在的值，所以来源不可靠的文件也不会让属性拿到别的类型。只有属性自己是后来才登记的，才会到那时发现值不对，按上一条处理。
- 读 `.lnvlb` 时，设值的属性和它用的输入登记的类型不同，拒绝整个文件。编译器只合并类型相同的输入，不会写出这样的文件。

### 8.1 播放按钮

```c
static LnvResult play_button_machine(LnvContext *ctx, LnvMachine **out)
{
    const LnvValue one = lnv_value_float(1.0f);
    const LnvMachineSetter paused[] = {{"play", "opacity", one, NULL}, {"play", "scale", one, NULL}};
    const LnvMachineSetter playing[] = {{"pause", "opacity", one, NULL}, {"pause", "scale", one, NULL}};
    const LnvMachineSetter loading[] = {{"ring", "opacity", one, NULL}};
    const LnvMachineSetter error[] = {{"error", "opacity", one, NULL}};
    const LnvEasing ease = lnv_easing_preset(LNV_EASE_EASE_IN_OUT);
    const LnvKeyframe shake[] = {{0.0f, lnv_anim_value_f32(0.0f), ease}, {0.2f, lnv_anim_value_f32(-6.0f), ease}, {0.4f, lnv_anim_value_f32(6.0f), ease},
                                 {0.6f, lnv_anim_value_f32(-4.0f), ease}, {0.8f, lnv_anim_value_f32(4.0f), ease}, {1.0f, lnv_anim_value_f32(0.0f), ease}};
    const LnvMachineTrack shakes[] = {{"error", "translateX", shake, 6u, 0, 400 * LNV_NS_PER_MS, 0u}};
    const LnvMachineState states[] = {{"paused", paused, 2u, NULL, 0u}, {"playing", playing, 2u, NULL, 0u},
                                      {"loading", loading, 1u, NULL, 0u}, {"error", error, 1u, shakes, 1u}};
    LnvMachinePropertyTiming late = {"ring", "opacity", lnv_machine_timing(160 * LNV_NS_PER_MS, LNV_EASE_EASE_OUT)};
    LnvMachineDesc d = lnv_machine_desc_default();
    late.timing.delay_ns = 150 * LNV_NS_PER_MS;   /* a load that is over sooner shows no ring */
    d.states = states;
    d.state_count = 4u;
    d.timing = lnv_machine_timing(160 * LNV_NS_PER_MS, LNV_EASE_EASE_OUT);
    d.property_timings = &late;
    d.property_timing_count = 1u;
    return lnv_machine_create(ctx, &d, out);
}
```

`lnv_node_set_machine(ui, button, machine)` 一次，然后每次状态变了叫 `lnv_node_machine_go(ui, button, "loading")`。应用自己已经有一个 `switch` 的都可以这样用，不必把条件写成描述。一百个按钮用同一个 `machine`。

### 8.2 下拉刷新

```c
static LnvResult pull_machine(LnvContext *ctx, LnvMachine **out)
{
    const LnvValue one = lnv_value_float(1.0f), open = lnv_value_float(56.0f), half = lnv_value_float(180.0f), none = lnv_value_float(0.0f);
    const LnvMachineSetter pulling[] = {{"list", "translateY", none, "distance"}, {"arrow", "opacity", one, NULL}};
    const LnvMachineSetter armed[] = {{"list", "translateY", none, "distance"}, {"arrow", "opacity", one, NULL}, {"arrow", "rotate", half, NULL}};
    const LnvMachineSetter busy[] = {{"list", "translateY", open, NULL}, {"ring", "opacity", one, NULL}};
    const LnvMachineSetter done[] = {{"list", "translateY", open, NULL}, {"tick", "opacity", one, NULL}};
    const LnvMachineState states[] = {{"rest", NULL, 0u, NULL, 0u}, {"pulling", pulling, 2u, NULL, 0u}, {"armed", armed, 3u, NULL, 0u},
                                      {"busy", busy, 2u, NULL, 0u}, {"done", done, 2u, NULL, 0u}};
    const LnvMachineInput inputs[] = {{"distance", lnv_value_float(0.0f), false}, {"held", lnv_value_bool(false), false}, {"refreshed", lnv_value_bool(false), true}};
    const LnvMachineTest beyond[] = {{"held", LNV_MACHINE_EQ, 1.0f}, {"distance", LNV_MACHINE_GT, 64.0f}};
    const LnvMachineTest within[] = {{"held", LNV_MACHINE_EQ, 1.0f}, {"distance", LNV_MACHINE_LE, 64.0f}};
    const LnvMachineTest loose[] = {{"held", LNV_MACHINE_EQ, 0.0f}};
    const LnvMachineTransition go[] = {
        lnv_machine_when("rest", "armed", beyond, 2u), lnv_machine_when("pulling", "armed", beyond, 2u),
        lnv_machine_when("rest", "pulling", within, 2u), lnv_machine_when("armed", "pulling", within, 2u),
        lnv_machine_when("armed", "busy", loose, 1u), lnv_machine_when("pulling", "rest", loose, 1u),
        lnv_machine_on("busy", "done", "refreshed"), lnv_machine_after("done", "rest", 600 * LNV_NS_PER_MS)};
    LnvMachinePropertyTiming list = {"list", "translateY", lnv_machine_timing(0, LNV_EASE_LINEAR)};
    LnvMachineDesc d = lnv_machine_desc_default();
    list.timing.use_spring = true;
    list.timing.spring = lnv_spring_from_ratio(0.9f, 320.0f);
    d.states = states;
    d.state_count = 5u;
    d.transitions = go;
    d.transition_count = 8u;
    d.inputs = inputs;
    d.input_count = 3u;
    d.property_timings = &list;
    d.property_timing_count = 1u;
    return lnv_machine_create(ctx, &d, out);
}
```

手指动时叫 `lnv_node_machine_set_number(ui, node, "distance", y)`，按下和松开时叫 `lnv_node_machine_set_bool(ui, node, "held", …)`，刷新完叫 `lnv_node_machine_fire(ui, node, "refreshed")`。进入 `busy` 时开始刷新：

```c
static void pull_changed(LnvUi *ui, LnvUiEvent *e, void *app)
{
    const LnvMachineChangedEventArgs *a = (const LnvMachineChangedEventArgs *)e->args;
    LNV_UNUSED(ui);
    if (strcmp(a->to, "busy") == 0) start_refresh(app);
}
```

## 9. 先补四个属性

`Node` 多 `translateX`、`translateY`（DIP）、`rotate`（度）、`scale`，都是 `Float`，能绑定、能动，默认 0、0、0、1。画的时候在 `transform` 外面，次序是平移、旋转、缩放、`transform`，绕 `transformOrigin`。命中测试一样算。

没有它们，例子里七个有六个写不好：

- `transform` 是一整个矩阵。一边抖一边放大，两样抢同一个属性；转过 180° 会抄近路往回转。
- 绑定不能只给矩阵里的一个数，布局里“跟着手指走”就没法写。

四个名字在元数据、例子和测试里自己写的控件中都没有用过。应用自己的控件类登记了同名的属性时，规则和别的内建属性一样：类型不同就登记失败（`LNV_ERR_INVALID_ARGUMENT`，“property 'scale' conflicts with the one of that name that there is already”）；也是 `Float` 就是同一个属性，**它的值会把整个节点放大**。指南 07 章写明，要另有意思的换个名字。

CSS 后来补上 `translate`、`rotate`、`scale`，也是同样的原因。不用状态机的程序也用得上。

## 10. 体积、开销、上限

目标，都用 Release x64 量，右边是做完以后的数：

| 程序 | 目标 | 实际 |
|---|---|---|
| 不用状态机的界面程序 | 1 KB 以内（四个属性、动画槽多一种、几处空指针判断） | 2.0 KB：四个属性 1.5，状态机 0.5 |
| 不用状态机、会读布局的程序，再多 | 只读 `.lnvlb` 3 KB 以内，读文本 5 KB 以内（review-07） | 1.5 KB 和 0.5 KB。原来是 19 KB 和 46 KB：检查、解码、运行时跟着载入函数走，用不用都在 |
| C 里用 | 再 12 KB 以内 | 37 KB。压过一次（两个文件按 `/Os` 编，原来 46.6）。估计的依据错了：`ui_motion.c` 链进程序里实际是 34 KB，不是 16.5 KB。其中描述的检查和复制占 9，速度接得上的那一套（§4.1）占 8 |
| 布局里用，只读 `.lnvlb`（`lnv_layout_enable_machines_binary`） | 和 C 里用的一起算 | 54 KB：界面那一半 33，运行时 11（把文件里的描述变成 `LnvMachineDesc`、绑定、热重载、事件），解码和逐项查范围 5.5，其余是用到的颜色、日期。`MACH` 段有七种记录，每一种都要查范围，不能相信文件 |
| 布局里用，运行时读文本（`lnv_layout_enable_machines`） | 同上 | 87 KB：比上一行多的是检查器 33。压过一次（检查那个文件按 `/Os` 编，原来 40）。键的 `id` 要在节点下面找、值要按那个控件的属性查、时间要一层层继承、转换要看先后和绕圈，诊断各有自己的话 |

- 用函数表接上，和入场退场一样：只有 `lnv_node_set_machine` 和两个 `lnv_layout_enable_machines` 引用它。布局的运行时经过另一张表（§7）。`check_unused_parts.py` 看着：`ui.unused_styles`、`layout.unused_machines`（读布局而没有打开的程序里一个都没有）、`layout.unused_checker`（只读 `.lnvlb` 的状态机不带检查器），每条都有正反两个程序；后两条只在按函数丢掉没用代码的编译里有意思（Release）。
- **不动时**：每帧花 0，不重画，`lnv_ui_needs_frame` 为假；有 `after` 在等时给出那个时刻。节点的结构不变大：状态机的值在自己的一张表里，挂在节点现有的动画槽链表的末尾，所以别的动画查找时不会多看一眼。
- **在动时**：一个属性 304 字节（盖住值的 96、怎么走的 208），走到位就还回去 208，状态不写它了再还 96；还回去的留着给下一个用。1000 个状态机各三个属性同时在动，一帧 0.55 到 0.68 毫秒（中位数；最慢的 5 % 到 1.4），全部换状态的那一帧 0.8 到 0.95 毫秒；同样的 3000 个属性用 `lnv_node_animate_to` 是 5.2 到 6.1 毫秒。稳态不分配。
- 上限写在 §8 的宏里，超过时创建失败，写明是哪一个。

## 11. 检查器

`lnv_inspect_snapshot` 带 `LNV_INSPECT_SNAP_PROPERTIES` 时，有状态机的节点多一行（JSON 里是 `machine` 对象）：

```
machine: busy, for 1240 ms, from armed by condition; moving: list.translateY, ring.opacity; inputs: distance=71, held=false
```

怎么来的是四种：`by condition`、`by trigger <名字>`、`by time`、`by go`（应用叫了 `lnv_node_machine_go`）；还在开始的状态就没有 `from`。节点自己的属性写 `self.opacity`。`moving` 是正在走向目标、或者正在放关键帧的，已经跟上输入、只是跟着它走的不算。触发器没有值，不列。

布局里的输入没有名字，写编号和路径：`#0 pull.distance=71`；条件写它通向哪里：`#1 to armed [pull.held]=true`，方括号里是表达式看的第一个路径。只写路径不行：同一个 `player.status` 会出现三次，看不出哪个是哪个。

JSON：`"machine": {"state", "ms", "from", "by", "trigger", "stopped", "moving": [{"target", "property"}], "inputs": {名字: 值}}`，没有的不写；`moving` 里节点自己的没有 `target`。

停在第 8 步的多写 `stopped: 8 transitions in one update (a <-> b)`。属性的来源多一种 `machine`。画廊、Studio 里画状态图不在这次。

## 12. 测试

1. **次序**：§3 的每一条各一个用例；同一串事件分在一帧和分在几帧，最后的状态和事件相同；同一段录下来的输入放两遍，每帧的值逐位相同。
2. **不跳**：随机的状态、随机的时刻换状态，相邻两帧的差不超过速度乘时间加一个小量；曲线和弹簧各算一遍。到终点以后，值和直接设的逐位相同。每 50 毫秒在两个状态之间换一次，两边目标相同的属性按第一次的时间到位。125 Hz 的输入配 144 Hz 的更新，松手的时刻逐帧移动，速度的误差都在 15 % 以内；停住 100 毫秒再松手是 0。松手的那次更新里把输入设回 0，起点仍是手指放开的位置。
3. **对照**：另写一份最笨的状态机（每帧从头求值、不缓存），随机描述加随机事件，比状态、事件和值。
4. **层次**：§5 每一行一个用例，包括动画盖住时换状态、放完以后露出来的值；晚出现的目标撞上别的状态机。
5. **来回跳**：两条都成立的转换，停在第 8 步的状态，日志一条，之后 `lnv_ui_needs_frame` 为假；改了输入又活过来；输入每帧都变时日志仍是一条，恢复以后再停住才有第二条。
6. **寿命**：在事件里销毁节点、换掉状态机、销毁目标节点；目标被 `when` 拿掉又回来，不在的时候问到的值；`ListView` 的行回收；热重载。没有打开状态机的程序遇到 `machine` 时的错误。
7. **减少动画**（含 `essential` 的属性照常放）、窗口最小化、第一次出现、看不见时换状态。
8. **分配失败**逐个试；稳态 0 次分配；1000 个状态机的速度。
9. **fuzz**：`fuzz_machine` 从字节读出描述和事件串，检查每次更新最多 8 步、值有限、两遍相同。现有的 `fuzz_layout_syntax`、`fuzz_layout_sema_inc`、`fuzz_layout_binary` 各加七个例子和改坏的版本作语料。
10. **参考图**：播放按钮四个状态和下拉刷新五个状态到位后的样子；例子②松手后第 1、3、6 帧各一张。

## 13. 分几批

1. 四个属性（§9），单独一个提交。
2. 状态机本身和 C 接口，测试 1 到 8，`fuzz_machine`。
3. 布局：语法检查、`.lnvlb`、运行时、语言服务、热重载。
4. 检查器、指南一节（从“播放按钮”讲到“下拉刷新”，每个例子能编译）、画廊一页、`SKILL.md`。

## 14. 问过的问题

五条都照建议定了（架构师，2026-12-29）。

1. **减少动画时，颜色和不透明度也直接到终点吗？** 任务书写的是直接到终点。现在的样式过渡和入场退场却保留颜色和不透明度的变化（`RFC-0046` §7），因为淡入淡出不会让人头晕。**建议**：和它们一样，颜色、画刷、不透明度照常变，最多 150 毫秒，其余直接到终点；关键帧仍然不放。同一个按钮的悬停会淡、换状态却闪一下，看着像坏了。
2. **四个新属性（§9）加不加？** **建议**加。不加也能做状态机，但②在布局里写不出来，①⑤⑥⑦要写成一整个 `transform`，抖动和缩放不能同时放。
3. **关键帧用自己的 `LnvMachineTrack`，不用 `LnvStoryboard`，行不行？** **建议**这样。故事板按编号认属性，而应用自己的控件的编号每个界面不同，描述就不能共用；例子也用不到它的分组和标记。取值用的还是 `lnv_anim_track_sample`，不写第二套。
4. **布局里的名字叫 `machine`**，里面是 `states`、`transitions`、`timing`。`states` 单独做字段名更短，但和 `LnvStates`、样式里的“状态”（悬停、按下）撞在一起，文档里说不清。**建议**用 `machine`。自己写的控件如果有叫 `machine` 的属性，布局里就写不了它了，和 `style` 一样列进保留字。
5. **运行时读文本布局的程序，不用状态机也多 5 KB**（§10 最后一行），接受吗？**建议**接受：发布的程序该用 `.lnvlb`，只多 1.5 KB。
