# app 模块工业真源码调研（阶段①，2026-11-29）

> 时效：2026-11-30 已复核（数字截至各自 HEAD 时点；最新口径以 `docs/reports/t3/task1-final-2026-11-30.md` 为准）

- 真树：`/UserData/CodexWorkSpace/Go2cpp` @ `2edb520`（feat/isolated），**不是** `E:\CodexWorkspace\Go2Cpp` 旧副本。
- 读法：WSL2 无 node，未本地安装三个框架；本节按官方仓库**公开源码结构与函数签名**（URL 可复核）整理，
  行号不写死（会随 main 漂移），只写稳定函数名。对照对象：`src/app/gateway.cpp`（1798 行）现状。
- 现状基线：`Gateway::Impl::Match` 每请求拷贝候选路由到 vector 再 `stable_sort`（`gateway.cpp:855-885`）；
  `Dispatch` 复制整个 Request 且 `const std::string path = request.path()`（`:968-975`）；中间件仅全局一条链（`:1043`）。

## 1. Spring Boot 3.x（启动流程 / 过滤器 / 路由注册）

- 源码：`spring-boot-project/spring-boot/src/main/java/org/springframework/boot/SpringApplication.java:run(String...)`
  <https://github.com/spring-projects/spring-boot/blob/main/spring-boot-project/spring-boot/src/main/java/org/springframework/boot/SpringApplication.java>
- 启动阶段（`run` 内顺序，失败走 `listeners.failed` 后重抛）：
  1) `getRunListeners` → 2) `prepareEnvironment`（`environmentPrepared`）→ 3) `createApplicationContext`
  → 4) `prepareContext`（`applyInitializers`、`contextLoaded`）→ 5) `refreshContext`（`AbstractApplicationContext.refresh`：
  `onRefresh` 创建 Web 容器、`finishRefresh` 发 `ContextRefreshedEvent`）→ 6) `afterRefresh` → 7) `started` / `ready`
  （`AvailabilityChangeEvent`）→ 8) 失败时 `listeners.failed` + `handleRunFailure` 关 context。
- 中间件双链：Servlet `jakarta.servlet.Filter`（`ApplicationFilterChain.doFilter`，顺序由 `FilterRegistrationBean.order` 定，
  负值排容器过滤器前）+ Spring MVC `HandlerInterceptor.preHandle/postHandle/afterCompletion`（`DispatcherServlet.doDispatch` 调用）。
- 路由：`RequestMappingHandlerMapping.getHandlerInternal` → `getMappingsByDirectPath`（精确路径表）先查，
  未中再 `getMappingsByPattern`（模式表）；映射在 **context refresh 时**由 `afterPropertiesSet` 扫描 `@RequestMapping`
  一次性建 `MappingRegistry`，**请求期不扫描**。
- **抄什么**：① 启动阶段化 + 每阶段失败回调（网关 `Create` 失败要能回滚已监听 socket）；② 注册期建索引、
  请求期只查表；③ 过滤器「顺序号」显式化（我们的 `Use` 顺序=注册顺序，缺显式 priority）；④ 启动耗时打点。
- **不抄什么**：注解扫描/反射/BeanFactory/条件自动配置（无 IoC，成本远超收益）；`ApplicationContext` 生命周期事件总线
  （我们的 Config 注入点已够）；Servlet 容器线程模型（我们是固定 worker + 连接队列）。

## 2. Express.js 4.x（`app.use` 中间件链 / Router）

- 源码：`lib/application.js:app.use`、`lib/application.js:app.handle`
  <https://github.com/expressjs/express/blob/master/lib/application.js>
  `lib/router/index.js:proto.handle`、`proto.use`、`proto.route`；`lib/router/layer.js:Layer.handle_request`、`Layer.match`
  <https://github.com/expressjs/express/blob/master/lib/router/index.js>
- 结构：`app.use(fn)` 把 fn/子 app 包成 `Layer`（`path` 默认 `/`）压入 `this._router.stack`；`app.handle(req,res,cb)`
  只做 `this._router.handle(req,res,cb)`；`proto.handle` 用 `idx` 游标 + `next()` 闭包**迭代**遍历 stack
  （不递归）；`proto.route` 一个 path 建 `Route`，每个 method 一个 `Layer` 进 `route.stack`，`Route.dispatch` 顺序执行；
  `Layer` 在**注册期**把 path 编译成 regexp（`path-to-regexp`）+ keys，`Layer.match` 每请求跑 regexp，
  命中后 `decode_param` 写 `req.params`（每参数一次 `decodeURIComponent` 分配）。
- **抄什么**：① `next()` 游标推进（我们的 `InvokeChain(chain, index, ...)` 已是递归，深度大时爆栈风险，改迭代）；
  ② **错误中间件**（4 参 `handle_error` 让我们只有 500 兜底，缺「业务可捕获并降级」）；③ **按前缀挂载**
  （`app.use('/api', router)` 让我们只能全局挂）；④ 注册期编译 pattern（我们 `MatchPath` 每请求 `SplitPath` 分配）。
- **不抄什么**：正则逐路由匹配（静态/参数/通配分类 + 哈希/树更便宜）；每参数 `decodeURIComponent`（我们不解码，
  语义不同需文档写明）；Express 4 不自动捕获 async rejection（我们无 async）；`app._router` 单例继承链。

## 3. Gin 1.x（radix 路由树 / HandlerChain）

- 源码：`gin.go:Engine.addRoute`、`gin.go:Engine.handleHTTPRequest`；`tree.go:node.addRoute`、`node.getValue`
  <https://github.com/gin-gonic/gin/blob/master/gin.go>、<https://github.com/gin-gonic/gin/blob/master/tree.go>
- 结构：`Engine.addRoute(method, path, handlers)` → 该 method 的 `tree.addRoute`（压缩前缀树，`wildChild` 标记
  `:param`/`*catchAll`；`maxParams` 预计算）。`handleHTTPRequest`：按 `c.Request.Method` 取树，`tree.getValue(path, params)`
  一次下降；命中后 `c.handlers = value.handlers`、`c.fullPath = value.fullPath`、`c.Next()`。
  `HandlersChain = []HandlerFunc`，**注册期** `combineHandlers` 把「全局中间件 + 路由 handler」拼成一条链，请求期零拼接；
  `c.index` 游标 + `c.Next()` 循环；`c.Abort()` 只置 `index = abortIndex` 截断。`Params` 是 slice，`c.Params` 复用。
- **抄什么**：① **每 method 独立索引**（我们 `Match` 先按 method 过滤再排序，可省）；② **注册期拼链**（我们每请求
  `SnapshotMiddlewares()` 拷贝整个 vector 并 `std::function` 组装 tail，每请求至少 2 次堆分配）；③ **路径参数复用**
  （我们 `PathParams = unordered_map<string,string>` 每请求构造 + 每参数一次 string 分配）；④ `Abort` 的显式截断语义。
- **不抄什么**：`sync.Pool` 复用 Context（我们 Request/Response 在连接线程栈上，无需池）；每请求 `defer recover`
  （我们异常关闭，错误走 `Result`）；radix 树的 `wildChild` 回溯复杂度（我们路由规模小，静态哈希 + 段数桶足够）。

## 4. 三条可落地结论（本轮 ④ 采用）

| # | 结论 | 落点 | 预期收益 |
|---|---|---|---|
| A | 注册期建索引、请求期查表；静态路由哈希 O(1)，参数路由按段数分桶，通配按前缀长度降序 | `gateway.cpp` 新增 `RouteIndex` | 路由匹配 1e6 从 O(N log N)/请求 → O(1) 平均、零候选 vector |
| B | 中间件注册表：内置中间件按名字注册一次，`Config.middlewares` 按名装配；新增内置件改 2 处 | `gateway.hpp/.cpp` 新增 `MiddlewareRegistry` | 新增中间件改 4 处 → 2 处 |
| C | 配置热重载：`LoadConfig` 支持 `replace` 原子替换 + 失败回滚 + `config_version`；重载失败旧表不变 | `gateway.cpp` | 从「增量覆盖、非事务」→ 事务性热重载 |

## 5. 不抄清单（明确决策）

- Spring 的 IoC/注解/自动配置、启动事件总线：与「零依赖、显式注入」定位冲突。
- Express 的正则逐路由 + `decodeURIComponent`：我们不做 URL 解码，语义需在 app.md 写明。
- Gin 的 `sync.Pool`/`recover`：无 GC 压力场景，且异常已关闭。
- 三家都有的「每请求 Context 对象池」：我们的 worker 栈上对象生命周期已最短，池化只会增加复杂度。
