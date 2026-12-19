#include "ai/app_case_author.h"

#include "ai/privacy_guard.h"
#include "engine/failure_attributor.h"
#include "util/qt_compat.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>

namespace wv {

namespace {

QString nowIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QJsonArray toJsonStrArr(const QStringList &list) {
    QJsonArray arr;
    for (const QString &s : list) arr.append(s);
    return arr;
}

QStringList fromJsonStrArr(const QJsonArray &arr) {
    QStringList out;
    for (const QJsonValue &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) out.append(s);
    }
    return out;
}

struct KnownSoftwareDef {
    const char *family;
    const char *canonicalName;
    const char *domainCategory;
    const char *profileId;
    QStringList keywords;
    QList<ProductDocModule> modules;
};

ProductDocModule makeMod(const QString &id,
                         const QString &name,
                         CategoryId cat,
                         const QString &summary,
                         const QStringList &features,
                         const QStringList &menus,
                         const QStringList &shortcuts) {
    ProductDocModule m;
    m.moduleId = id;
    m.moduleName = name;
    m.defaultCategory = cat;
    m.summary = summary;
    m.subFeatures = features;
    m.menuPaths = menus;
    m.shortcuts = shortcuts;
    return m;
}

const QList<KnownSoftwareDef> &knownCatalog() {
    static const QList<KnownSoftwareDef> kCatalog = {
        {
            "microsoft_word",
            "Microsoft Word",
            "office_word",
            "PROFILE_OFFICE",
            {"winword", "microsoft word", "ms word", "word 2024", "word 2021", "word 2019", "word 2016", "office word"},
            {
                makeMod("FILE", "文件与后台管理", CategoryId::Lifecycle,
                        "新建空白/模板文档、打开、保存、另存为、文档属性、信息与关闭恢复",
                        {"新建空白文档", "从模板新建", "打开本地DOCX", "保存文档", "另存为DOCX/RTF", "最近使用文档", "文档保护与属性", "窗口关闭与重载"},
                        {"文件 > 新建", "文件 > 打开", "文件 > 保存", "文件 > 另存为", "文件 > 信息", "文件 > 选项"},
                        {"Ctrl+N", "Ctrl+O", "Ctrl+S", "F12"}),
                makeMod("HOME_FONT", "开始：剪贴板与字体格式", CategoryId::Interaction,
                        "复制粘贴、格式刷、字体字号、加粗斜体下划线、颜色高亮、清除格式",
                        {"剪贴板复制粘贴", "选择性粘贴纯文本", "字体切换(中英文)", "字号增大与减小", "加粗斜体下划线", "删除线与上下标", "字体颜色与突出显示", "格式刷与清除格式"},
                        {"开始 > 剪贴板 > 粘贴", "开始 > 字体 > 字体", "开始 > 字体 > 字号", "开始 > 字体 > 加粗", "开始 > 字体 > 字体颜色", "开始 > 字体 > 清除所有格式"},
                        {"Ctrl+C", "Ctrl+V", "Ctrl+B", "Ctrl+I", "Ctrl+U"}),
                makeMod("HOME_PARA", "开始：段落排版与样式", CategoryId::Render,
                        "对齐方式、行距缩进、项目符号编号、多级列表、边框底纹与标题样式",
                        {"左中右两端对齐", "行距与段前段后距", "增加与减少缩进", "项目符号列表", "自动编号与多级列表", "段落边框与底纹", "应用标题样式1-3", "显示隐藏编辑标记"},
                        {"开始 > 段落 > 项目符号", "开始 > 段落 > 编号", "开始 > 段落 > 行和段落间距", "开始 > 段落 > 边框", "开始 > 样式 > 标题 1"},
                        {"Ctrl+L", "Ctrl+E", "Ctrl+R", "Ctrl+J"}),
                makeMod("INSERT_TABLE", "插入：表格与行列操作", CategoryId::Interaction,
                        "插入表格、插入列、插入行、合并拆分单元格、表格样式、自动调整列宽",
                        {"插入标准行列网格表格", "自定义行列数插入表格", "表格工具-在左侧插入列", "表格工具-在右侧插入列", "表格工具-在上方插入行", "表格工具-在下方插入行", "合并与拆分单元格", "拆分表格与自动调整列宽", "表格边框样式与底纹"},
                        {"插入 > 表格 > 插入表格", "插入 > 表格 > 绘制表格", "表格布局 > 行和列 > 在左侧插入", "表格布局 > 行和列 > 在右侧插入", "表格布局 > 行和列 > 在上方插入", "表格布局 > 行和列 > 在下方插入", "表格布局 > 合并 > 合并单元格", "表格布局 > 合并 > 拆分单元格"},
                        {"Tab", "Shift+Tab"}),
                makeMod("INSERT_MEDIA", "插入：图片、形状、图表与对象", CategoryId::Render,
                        "插入本地图片、图形形状、SmartArt、嵌入式图表、文本框、艺术字与公式符号",
                        {"插入本地图片并缩放", "图片环绕方式切换", "插入基础矩形箭头形状", "形状填充与轮廓样式", "插入SmartArt流程图", "插入柱状图折线图", "插入文本框与艺术字", "插入数学公式与特殊符号"},
                        {"插入 > 插图 > 图片", "插入 > 插图 > 形状", "插入 > 插图 > SmartArt", "插入 > 插图 > 图表", "插入 > 文本 > 文本框", "插入 > 符号 > 公式", "插入 > 符号 > 符号"},
                        {"Alt+N"}),
                makeMod("HEADER_REF", "页眉页脚、页码与目录引用", CategoryId::Interaction,
                        "页眉页脚编辑、页码格式、超链接、书签、自动目录、脚注尾注与题注",
                        {"插入与编辑页眉", "插入与编辑页脚", "插入页码与首页不同", "插入超链接与书签", "自动生成多级目录", "更新目录与域代码", "插入脚注与尾注", "交叉引用与题注"},
                        {"插入 > 页眉和页脚 > 页眉", "插入 > 页眉和页脚 > 页脚", "插入 > 页眉和页脚 > 页码", "插入 > 链接 > 链接", "引用 > 目录 > 目录", "引用 > 脚注 > 插入脚注"},
                        {"Ctrl+K", "F9"}),
                makeMod("LAYOUT", "页面布局与分栏设置", CategoryId::Render,
                        "页边距、纸张方向、纸张大小、多栏排版、分隔符、行号与水印背景",
                        {"切换常规/窄/宽页边距", "纸张方向纵向/横向切换", "A4/A3/Letter纸张大小", "单栏/两栏/三栏切换", "插入分页符与分节符", "显示行号与断字设置", "设置页面水印与边框", "段落精确缩进间距"},
                        {"布局 > 页面设置 > 页边距", "布局 > 页面设置 > 纸张方向", "布局 > 页面设置 > 纸张大小", "布局 > 页面设置 > 分栏", "布局 > 页面设置 > 分隔符", "设计 > 页面背景 > 水印"},
                        {"Ctrl+Return"}),
                makeMod("REVIEW", "审阅：批注、修订与校对", CategoryId::Interaction,
                        "拼写语法检查、字数统计、新建批注、开启修订模式、接受拒绝修订与文档比较",
                        {"拼写和语法检查弹窗", "字数统计弹窗核验", "新建与回复批注", "开启与关闭修订模式", "切换所有标记/简单标记", "审阅窗格开闭", "接受与拒绝单条修订", "保护文档限制编辑"},
                        {"审阅 > 校对 > 拼写和语法", "审阅 > 校对 > 字数统计", "审阅 > 批注 > 新建批注", "审阅 > 修订 > 修订", "审阅 > 更改 > 接受"},
                        {"F7", "Ctrl+Shift+E"}),
                makeMod("VIEW", "视图：缩放、导航与多窗格", CategoryId::Render,
                        "页面视图/大纲/草稿/阅读视图、标尺网格线、导航窗格、缩放比例与拆分窗口",
                        {"页面视图与Web版式切换", "大纲视图与草稿视图", "显示隐藏标尺与网格线", "导航窗格开关与跳转", "显示比例缩放弹窗", "单页/多页/页宽适配", "新建窗口与并排查看", "拆分与取消拆分窗口"},
                        {"视图 > 视图 > 页面视图", "视图 > 显示 > 标尺", "视图 > 显示 > 导航窗格", "视图 > 缩放 > 显示比例", "视图 > 窗口 > 拆分"},
                        {"Ctrl+F"}),
                makeMod("FIND_UNDO", "查找替换、撤销重做与快捷键", CategoryId::Interaction,
                        "查找定位、批量替换、通配符查找、连续撤销重做与常用编辑快捷键",
                        {"打开查找导航栏", "打开查找和替换对话框", "定位到指定页/节/行", "全选与连续输入文本", "多步撤销(Ctrl+Z)", "多步重做(Ctrl+Y)", "F4重复上一操作", "Esc退出弹窗与菜单"},
                        {"开始 > 编辑 > 查找", "开始 > 编辑 > 替换", "开始 > 编辑 > 选择"},
                        {"Ctrl+H", "Ctrl+G", "Ctrl+Z", "Ctrl+Y", "Ctrl+A"}),
                makeMod("EXPORT_PRINT", "导出 PDF 与打印预览", CategoryId::Render,
                        "打印预览渲染、页面范围设置、导出 PDF/XPS 与分页一致性",
                        {"打开打印预览界面", "打印份数与双面设置", "页面缩放多版合一预览", "导出为PDF文档", "PDF字体嵌入与书签", "打印预览Esc返回编辑"},
                        {"文件 > 打印", "文件 > 导出 > 创建 PDF/XPS"},
                        {"Ctrl+P"}),
                makeMod("STABILITY", "高频编辑稳定性与异常恢复", CategoryId::Stress,
                        "高频快捷键切换、连续 Ribbon 选项卡切换、内存增长观测与干净退出",
                        {"高频选项卡连续切换", "连续撤销重做高频压力", "长时稳态内存无泄漏", "主窗口ANR响应探测", "多弹窗连续Esc恢复", "优雅退出零僵尸进程"},
                        {"视图 > 窗口 > 切换窗口"},
                        {"Escape"})
            }
        },
        {
            "microsoft_excel",
            "Microsoft Excel",
            "office_spreadsheet",
            "PROFILE_OFFICE",
            {"excel", "microsoft excel", "ms excel", "excel 2024", "excel 2021", "excel 2019", "office excel"},
            {
                makeMod("FILE", "工作簿文件与后台视图", CategoryId::Lifecycle,
                        "新建空白工作簿、打开XLSX/CSV、保存、另存为、工作簿信息与选项",
                        {"新建空白工作簿", "打开XLSX工作簿", "保存工作簿", "另存为XLSX/CSV", "最近打开文件列表", "选项设置对话框", "工作簿保护信息", "窗口关闭恢复"},
                        {"文件 > 新建", "文件 > 打开", "文件 > 保存", "文件 > 另存为", "文件 > 选项"},
                        {"Ctrl+N", "Ctrl+O", "Ctrl+S", "F12"}),
                makeMod("HOME_CELL", "开始：单元格格式、字体与对齐", CategoryId::Render,
                        "字体字号、边框填充、合并后居中、自动换行、数字货币百分比小数位格式",
                        {"单元格字体与字号设置", "单元格加粗斜体边框", "单元格填充色与字体色", "水平垂直对齐方式", "自动换行切换", "合并后居中与取消合并", "数字格式(常规/数值/货币/百分比/日期)", "增加与减少小数位数"},
                        {"开始 > 字体 > 边框", "开始 > 对齐方式 > 自动换行", "开始 > 对齐方式 > 合并后居中", "开始 > 数字 > 数字格式"},
                        {"Ctrl+1", "Ctrl+B", "Ctrl+I", "Ctrl+U"}),
                makeMod("ROWS_COLS", "行列与工作表操作（含插入列/插入行）", CategoryId::Interaction,
                        "插入单元格、插入工作表列、插入工作表行、行高列宽自动调整、隐藏与工作表切换",
                        {"插入单元格右移下移", "插入工作表列(插入列)", "插入工作表行(插入行)", "插入新工作表", "调整列宽与最适合列宽", "调整行高与最适合行高", "隐藏与取消隐藏行列", "工作表重命名与标签切换", "右键菜单插入列与行"},
                        {"开始 > 单元格 > 插入 > 插入单元格", "开始 > 单元格 > 插入 > 插入工作表行", "开始 > 单元格 > 插入 > 插入工作表列", "开始 > 单元格 > 插入 > 插入工作表", "开始 > 单元格 > 格式 > 行高", "开始 > 单元格 > 格式 > 列宽", "开始 > 单元格 > 格式 > 自动调整列宽"},
                        {"Ctrl+Shift+Equal", "Alt+I"}),
                makeMod("FORMULAS", "公式与函数引擎", CategoryId::Interaction,
                        "自动求和、常用函数插入、名称管理器、公式审核、追踪引用与重算选项",
                        {"插入函数向导对话框", "自动求和SUM/平均值AVERAGE", "逻辑函数IF/AND/OR计算", "查找引用VLOOKUP/XLOOKUP", "文本日期函数计算", "名称管理器定义名称", "显示公式模式切换", "错误检查与公式求值", "手动与自动计算选项"},
                        {"公式 > 函数库 > 插入函数", "公式 > 函数库 > 自动求和", "公式 > 定义的名称 > 名称管理器", "公式 > 公式审核 > 显示公式", "公式 > 计算 > 计算选项"},
                        {"Shift+F3", "Alt+Equal", "F9"}),
                makeMod("DATA_OPS", "数据：排序、筛选、分列与验证", CategoryId::Interaction,
                        "升序降序排序、自定义多列排序、自动筛选、数据分列、删除重复项与数据验证",
                        {"单列升序降序排序", "自定义多条件排序弹窗", "开启与关闭自动筛选", "筛选条件与清除筛选", "文本分列向导", "快速填充与合并计算", "数据验证下拉列表", "分组创建与分级显示"},
                        {"数据 > 排序和筛选 > 排序", "数据 > 排序和筛选 > 筛选", "数据 > 数据工具 > 分列", "数据 > 数据工具 > 数据验证", "数据 > 分级显示 > 创建组"},
                        {"Ctrl+Shift+L"}),
                makeMod("PIVOT_COND", "数据透视表、表格与条件格式", CategoryId::Render,
                        "插入数据透视表、超级表(Ctrl+T)、条件格式色阶数据条与切片器",
                        {"插入数据透视表向导", "推荐的数据透视表", "转换为智能表格(Ctrl+T)", "条件格式突出显示规则", "条件格式数据条与色阶", "条件格式图标集与管理规则", "插入切片器筛选", "刷新透视表数据"},
                        {"插入 > 表格 > 数据透视表", "插入 > 表格 > 表格", "开始 > 样式 > 条件格式 > 突出显示单元格规则", "开始 > 样式 > 条件格式 > 数据条", "开始 > 样式 > 条件格式 > 色阶", "插入 > 筛选器 > 切片器"},
                        {"Ctrl+T"}),
                makeMod("CHARTS", "插入：图表、迷你图与图形对象", CategoryId::Render,
                        "柱形图、折线图、饼图、散点图、组合图、迷你图、形状与图片插入",
                        {"推荐的图表预览", "插入簇状柱形图", "插入折线图", "插入饼图与圆环图", "插入散点图", "图表样式与元素布局", "插入折线/柱形迷你图", "插入形状与文本框"},
                        {"插入 > 图表 > 推荐的图表", "插入 > 图表 > 插入柱形图或条形图", "插入 > 图表 > 插入折线图或面积图", "插入 > 图表 > 插入饼图或圆环图", "插入 > 迷你图 > 折线", "插入 > 插图 > 形状"},
                        {"Alt+F1", "F11"}),
                makeMod("PAGE_LAYOUT", "页面布局、打印区域与分页符", CategoryId::Render,
                        "页边距、横向纵向、打印区域、分页符、打印标题行与缩放适应一页",
                        {"页边距预设切换", "纸张方向横向与纵向", "纸张大小A4/A3设置", "设置与取消打印区域", "插入与重置分页符", "设置打印标题行", "工作表网格线与标题打印开关", "宽度/高度调整为一页"},
                        {"页面布局 > 页面设置 > 页边距", "页面布局 > 页面设置 > 纸张方向", "页面布局 > 页面设置 > 打印区域", "页面布局 > 页面设置 > 分隔符", "页面布局 > 页面设置 > 打印标题"},
                        {"Ctrl+P"}),
                makeMod("REVIEW_EXCEL", "审阅：批注、注释与工作表保护", CategoryId::Interaction,
                        "拼写检查、新建批注/注释、显示所有批注、工作表保护与工作簿共享",
                        {"拼写检查对话框", "新建单元格批注", "显示或隐藏所有批注", "保护工作表选项弹窗", "保护工作簿结构弹窗", "允许编辑区域配置", "工作簿统计信息"},
                        {"审阅 > 校对 > 拼写检查", "审阅 > 批注 > 新建批注", "审阅 > 保护 > 保护工作表", "审阅 > 保护 > 保护工作簿"},
                        {"F7", "Shift+F2"}),
                makeMod("VIEW_FREEZE", "视图：冻结窗格、拆分与缩放", CategoryId::Render,
                        "普通/分页预览/页面布局视图、冻结首行首列、拆分窗格、网格线编辑栏与缩放",
                        {"普通视图与分页预览切换", "页面布局视图切换", "冻结首行", "冻结首列", "冻结拆分窗格与取消冻结", "拆分与隐藏窗口", "网格线/编辑栏/标题显示开关", "缩放比例与缩放到选定区域"},
                        {"视图 > 工作簿视图 > 分页预览", "视图 > 显示 > 网格线", "视图 > 显示 > 编辑栏", "视图 > 窗口 > 冻结窗格 > 冻结拆分窗格", "视图 > 窗口 > 冻结窗格 > 冻结首行", "视图 > 窗口 > 冻结窗格 > 冻结首列", "视图 > 窗口 > 拆分"},
                        {"Ctrl+F"}),
                makeMod("EDIT_SHORTCUT", "查找替换、定位填充与快捷键", CategoryId::Interaction,
                        "查找替换、定位条件(空值/公式/常量)、撤销重做、选择性粘贴与填充柄",
                        {"查找对话框与全簿查找", "替换对话框", "定位条件(Ctrl+G)弹窗", "单元格区域全选与导航", "连续多步撤销重做", "选择性粘贴数值/公式/转置", "向下填充(Ctrl+D)向右填充(Ctrl+R)", "F2单元格内编辑"},
                        {"开始 > 编辑 > 查找和选择 > 查找", "开始 > 编辑 > 查找和选择 > 替换", "开始 > 编辑 > 查找和选择 > 定位条件", "开始 > 编辑 > 填充"},
                        {"Ctrl+H", "Ctrl+G", "Ctrl+Z", "Ctrl+Y", "Ctrl+D", "Ctrl+R", "F2"}),
                makeMod("EXPORT_STRESS", "导出 PDF/CSV 与高频操作稳定性", CategoryId::Stress,
                        "导出 PDF、打印预览、高频 Ribbon 切换、大网格滚动响应与干净退出",
                        {"导出工作簿为PDF", "打印预览分页无截断", "高频切换功能区选项卡", "连续插入列与撤销高频稳态", "稳态内存增长监测", "优雅退出零残留进程"},
                        {"文件 > 导出 > 创建 PDF/XPS", "文件 > 打印"},
                        {"Escape"})
            }
        },
        {
            "microsoft_powerpoint",
            "Microsoft PowerPoint",
            "office_presentation",
            "PROFILE_OFFICE",
            {"powerpnt", "powerpoint", "microsoft powerpoint", "ms powerpoint", "office powerpoint"},
            {
                makeMod("FILE", "演示文稿文件与后台管理", CategoryId::Lifecycle,
                        "新建空白演示文稿、主题模板、打开PPTX、保存另存为、导出与关闭",
                        {"新建空白演示文稿", "打开PPTX演示文稿", "保存演示文稿", "另存为PPTX/PDF", "演示文稿属性与检查", "选项配置对话框"},
                        {"文件 > 新建", "文件 > 打开", "文件 > 保存", "文件 > 另存为", "文件 > 导出"},
                        {"Ctrl+N", "Ctrl+O", "Ctrl+S", "F12"}),
                makeMod("SLIDES", "开始：幻灯片新建、版式与节", CategoryId::Interaction,
                        "新建幻灯片、切换版式、重置版式、新增节、复制重排与大纲缩略图",
                        {"新建标题内容幻灯片", "切换空白/两栏/比较版式", "重置幻灯片版式", "新建与重命名节", "复制幻灯片", "缩略图窗格导航切换"},
                        {"开始 > 幻灯片 > 新建幻灯片", "开始 > 幻灯片 > 版式", "开始 > 幻灯片 > 重置", "开始 > 幻灯片 > 节"},
                        {"Ctrl+M", "Ctrl+D"}),
                makeMod("TEXT_STYLE", "开始：字体、段落与绘图排列", CategoryId::Render,
                        "文本框字体字号、字符间距、项目符号分栏、文字方向、形状排列与对齐",
                        {"字体与字号调整", "加粗斜体文字阴影", "项目符号编号列表", "文本对齐与行距", "文字方向与分栏", "对象对齐与层级置顶置底"},
                        {"开始 > 字体 > 字体", "开始 > 段落 > 文字方向", "开始 > 绘图 > 排列", "开始 > 绘图 > 快速样式"},
                        {"Ctrl+B", "Ctrl+I", "Ctrl+E"}),
                makeMod("INSERT_TBL_MEDIA", "插入：表格行列、图片与图表", CategoryId::Interaction,
                        "插入表格及插入列/插入行、本地图片、屏幕截图、形状、SmartArt、图表与音视频",
                        {"插入演示表格", "表格工具插入列", "表格工具插入行", "合并与拆分表格单元格", "插入本地图片与裁剪", "插入形状与连接符", "插入SmartArt图示", "插入柱形/折线图表", "插入文本框与页眉页脚"},
                        {"插入 > 表格 > 表格", "表格布局 > 行和列 > 在左侧插入", "表格布局 > 行和列 > 在右侧插入", "插入 > 图像 > 图片", "插入 > 插图 > 形状", "插入 > 插图 > SmartArt", "插入 > 插图 > 图表", "插入 > 文本 > 文本框"},
                        {"Alt+N"}),
                makeMod("DESIGN", "设计：主题、变体与背景格式", CategoryId::Render,
                        "内置主题切换、配色变体、宽屏16:9/标准4:3大小、设置背景格式",
                        {"应用内置演示主题", "切换主题配色与字体变体", "幻灯片大小16:9与4:3切换", "打开设置背景格式窗格", "纯色渐变图片背景填充", "隐藏背景图形开关"},
                        {"设计 > 主题", "设计 > 变体", "设计 > 自定义 > 幻灯片大小", "设计 > 自定义 > 设置背景格式"},
                        {"Alt+G"}),
                makeMod("TRANSITIONS", "切换效果与计时设置", CategoryId::Render,
                        "淡出/推入/擦除/平滑切换效果、效果选项、持续时间、换片方式与预览",
                        {"应用淡出切换效果", "应用推入与擦除切换", "切换效果选项方向", "设置持续时间与声音", "预览幻灯片切换动画", "应用到全部幻灯片"},
                        {"切换 > 切换到此幻灯片", "切换 > 预览", "切换 > 计时 > 全部应用"},
                        {"Alt+K"}),
                makeMod("ANIMATIONS", "动画与动画窗格编排", CategoryId::Interaction,
                        "进入/强调/退出/路径动画、动画窗格开关、触发时机与动画刷",
                        {"添加进入淡出/飞入动画", "添加强调与退出动画", "打开与关闭动画窗格", "效果选项与顺序调整", "设置单击/上一动画同时触发", "动画刷与预览播放"},
                        {"动画 > 动画", "动画 > 高级动画 > 添加动画", "动画 > 高级动画 > 动画窗格", "动画 > 预览"},
                        {"Alt+A"}),
                makeMod("SLIDESHOW", "幻灯片放映与排练计时", CategoryId::Render,
                        "从头开始放映、从当前幻灯片放映、设置幻灯片放映、隐藏幻灯片与Esc退出演示",
                        {"从头开始放映(F5)与Esc退出", "从当前幻灯片放映(Shift+F5)", "自定义幻灯片放映弹窗", "设置幻灯片放映选项", "隐藏与取消隐藏幻灯片", "放映翻页与黑屏恢复"},
                        {"幻灯片放映 > 开始放映幻灯片 > 从头开始", "幻灯片放映 > 开始放映幻灯片 > 从当前幻灯片开始", "幻灯片放映 > 设置 > 设置幻灯片放映"},
                        {"F5", "Shift+F5", "Escape"}),
                makeMod("REVIEW_PPT", "审阅：拼写检查与批注协作", CategoryId::Interaction,
                        "拼写检查、新建批注、显示批注窗格与比较演示文稿",
                        {"拼写检查弹窗", "新建与编辑批注", "显示隐藏批注窗格", "上一个/下一个批注跳转"},
                        {"审阅 > 校对 > 拼写检查", "审阅 > 批注 > 新建批注", "审阅 > 批注 > 显示批注"},
                        {"F7"}),
                makeMod("VIEW_MASTER", "视图：母版、浏览视图与标尺参考线", CategoryId::Render,
                        "普通/大纲/幻灯片浏览/备注页/阅读视图、幻灯片母版、标尺网格线参考线与缩放",
                        {"普通与幻灯片浏览视图", "大纲与备注页视图", "进入与退出幻灯片母版", "标尺网格线参考线开关", "颜色灰度黑白视图", "适应窗口大小与缩放弹窗"},
                        {"视图 > 演示文稿视图 > 幻灯片浏览", "视图 > 母版视图 > 幻灯片母版", "视图 > 显示 > 标尺", "视图 > 显示 > 网格线", "视图 > 显示 > 参考线", "视图 > 缩放 > 适应窗口大小"},
                        {"Alt+W"}),
                makeMod("EDIT_SHORTCUT", "查找替换、撤销重做与对象编辑", CategoryId::Interaction,
                        "查找替换、全选对象、组合取消组合、撤销重做与常用快捷键",
                        {"查找文本弹窗", "替换文本与替换字体", "对象组合与取消组合", "连续多步撤销与重做", "复制粘贴对象与格式"},
                        {"开始 > 编辑 > 查找", "开始 > 编辑 > 替换", "开始 > 编辑 > 选择"},
                        {"Ctrl+F", "Ctrl+H", "Ctrl+Z", "Ctrl+Y", "Ctrl+G"}),
                makeMod("EXPORT_STRESS", "导出 PDF/图片与高频稳定性", CategoryId::Stress,
                        "导出 PDF、打印讲义预览、高频切换视图与选项卡、稳态内存与优雅退出",
                        {"导出演示文稿为PDF", "打印讲义多页预览", "高频选项卡切换稳态", "连续新建与撤销幻灯片", "稳态内存与ANR核验", "干净退出零僵尸"},
                        {"文件 > 导出 > 创建 PDF/XPS", "文件 > 打印"},
                        {"Ctrl+P", "Escape"})
            }
        },
        {
            "wps_office",
            "WPS Office",
            "office_suite",
            "PROFILE_OFFICE",
            {"wps", "et.exe", "wpp.exe", "kingsoft", "wps office", "wps writer", "wps spreadsheet", "wps presentation"},
            {
                makeMod("FILE", "文件与标签页管理", CategoryId::Lifecycle,
                        "多文档标签页新建、打开、保存、另存为、导出PDF与备份中心",
                        {"新建文字/表格/演示标签页", "打开本地文档", "保存与另存为", "备份与恢复中心", "文档属性与设置弹窗", "关闭单标签页与主窗口"},
                        {"文件 > 新建", "文件 > 打开", "文件 > 保存", "文件 > 另存为", "文件 > 导出为PDF"},
                        {"Ctrl+N", "Ctrl+O", "Ctrl+S", "F12"}),
                makeMod("HOME_FORMAT", "开始：字体段落与格式刷", CategoryId::Render,
                        "剪贴板、字体字号、加粗斜体、段落缩进对齐、项目符号与样式库",
                        {"字体与字号切换", "加粗斜体下划线颜色", "对齐与行距缩进", "项目符号与编号", "格式刷与清除格式", "应用样式与文字工具"},
                        {"开始 > 字体", "开始 > 段落", "开始 > 样式", "开始 > 文字工具"},
                        {"Ctrl+B", "Ctrl+I", "Ctrl+U", "Ctrl+C", "Ctrl+V"}),
                makeMod("INSERT_TABLE", "插入：表格、插入列/行与媒体对象", CategoryId::Interaction,
                        "插入表格、插入列、插入行、合并拆分、图片、形状、图表、页眉页脚与公式",
                        {"插入标准表格", "表格工具插入列", "表格工具插入行", "合并与拆分单元格", "插入图片与裁剪", "插入形状与文本框", "插入图表与公式符号", "插入页眉页脚与页码"},
                        {"插入 > 表格 > 插入表格", "表格工具 > 插入列", "表格工具 > 插入行", "插入 > 图片", "插入 > 形状", "插入 > 图表", "插入 > 页眉和页脚"},
                        {"Alt+N"}),
                makeMod("LAYOUT_VIEW", "页面布局与多视图缩放", CategoryId::Render,
                        "页边距、纸张方向大小、分栏、护眼/夜间模式、标尺网格、导航窗格与缩放",
                        {"页边距与纸张方向切换", "纸张大小与分栏", "打印区域与分页预览", "显示隐藏标尺网格线", "目录导航窗格开闭", "护眼模式与缩放比例"},
                        {"页面布局 > 页边距", "页面布局 > 纸张方向", "页面布局 > 纸张大小", "视图 > 标尺", "视图 > 导航窗格", "视图 > 显示比例"},
                        {"Ctrl+P"}),
                makeMod("FORMULA_DATA", "公式计算、数据筛选与透视分析", CategoryId::Interaction,
                        "公式函数、自动求和、排序筛选、条件格式、数据分列与数据透视表",
                        {"自动求和与函数向导", "多列排序与自动筛选", "条件格式规则", "数据分列与去重", "插入数据透视表", "冻结窗格首行首列"},
                        {"公式 > 插入函数", "数据 > 排序", "数据 > 筛选", "数据 > 分列", "插入 > 数据透视表", "视图 > 冻结窗格"},
                        {"Ctrl+Shift+L", "Alt+Equal"}),
                makeMod("REVIEW_TOOLS", "审阅、批注修订与查找替换", CategoryId::Interaction,
                        "拼写检查、字数统计、新建批注、修订开关、查找替换与撤销重做",
                        {"字数统计与拼写检查", "新建与删除批注", "开启关闭修订模式", "查找和替换弹窗", "连续撤销与重做", "文档权限与保护"},
                        {"审阅 > 字数统计", "审阅 > 新建批注", "审阅 > 修订", "开始 > 查找替换"},
                        {"Ctrl+F", "Ctrl+H", "Ctrl+Z", "Ctrl+Y"}),
                makeMod("EXPORT_STRESS", "导出 PDF、打印预览与高频稳定性", CategoryId::Stress,
                        "导出PDF、打印预览、高频标签/选项卡切换、内存稳态与优雅退出",
                        {"输出为PDF文档", "打印预览分页渲染", "高频功能区选项卡切换", "连续编辑撤销高频压测", "内存稳态无异常增长", "正常退出零僵尸"},
                        {"文件 > 打印", "文件 > 输出为PDF"},
                        {"Ctrl+P", "Escape"})
            }
        },
        {
            "chromium_browser",
            "Chromium / Edge / Chrome Browser",
            "browser",
            "PROFILE_BROWSER_NET",
            {"chrome", "msedge", "edge", "chromium", "brave", "opera", "vivaldi", "firefox"},
            {
                makeMod("TAB_NAV", "标签页、地址栏与导航控制", CategoryId::Interaction,
                        "新建关闭标签页、地址栏焦点、前进后退刷新、历史与书签",
                        {"新建标签页(Ctrl+T)", "关闭并恢复标签页", "地址栏聚焦(Ctrl+L)", "刷新与强刷页面", "前进后退导航", "书签栏与历史弹窗"},
                        {"菜单 > 新标签页", "菜单 > 历史记录", "菜单 > 书签"},
                        {"Ctrl+T", "Ctrl+L", "F5", "Ctrl+H", "Ctrl+D"}),
                makeMod("RENDER_ZOOM", "页面渲染、缩放与视口响应", CategoryId::Render,
                        "首屏渲染非黑屏、缩放放大缩小重置、全屏切换、查找与打印预览",
                        {"首屏非黑屏非花屏", "页面放大缩小与重置", "页内查找栏开闭", "打印预览渲染", "窗口缩放重绘", "开发者工具开关"},
                        {"菜单 > 缩放", "菜单 > 查找", "菜单 > 打印", "菜单 > 更多工具 > 开发者工具"},
                        {"Ctrl+F", "Ctrl+P", "Ctrl+0", "F12"}),
                makeMod("NET_DOWNLOAD", "网络连接、下载与隐私设置", CategoryId::Network,
                        "本地/网络连通探测、下载管理界面、设置页面与扩展管理",
                        {"打开下载管理页", "打开浏览器设置页", "扩展管理页响应", "网络连接与错误页处理", "清除缓存界面打开与取消"},
                        {"菜单 > 下载内容", "菜单 > 设置", "菜单 > 扩展程序"},
                        {"Ctrl+J"}),
                makeMod("STABILITY", "多标签稳定性与进程回收", CategoryId::Stress,
                        "高频标签切换、多进程监控、内存稳态与优雅关闭无残留",
                        {"高频快捷键与标签切换", "多进程树存活校验", "稳态内存增长监测", "优雅退出零僵尸进程"},
                        {"菜单 > 退出"},
                        {"Escape"})
            }
        },
        {
            "im_collab",
            "IM / Collaboration Suite",
            "im_collab",
            "PROFILE_IM_COLLAB",
            {"dingtalk", "wechat", "wxwork", "feishu", "lark", "qq", "tim", "teams", "slack", "zoom", "钉钉", "微信", "飞书"},
            {
                makeMod("LOGIN_MAIN", "登录态入口与主界面框架", CategoryId::Lifecycle,
                        "登录窗体识别、主界面导航栏、会话列表与窗口恢复",
                        {"主窗口渲染完整性", "左侧主导航切换", "全局搜索框唤起与Esc退出", "设置中心打开与关闭"},
                        {"主菜单 > 设置", "导航 > 消息", "导航 > 通讯录", "导航 > 工作台"},
                        {"Ctrl+F", "Escape"}),
                makeMod("CHAT_UI", "会话窗口与输入区交互", CategoryId::Interaction,
                        "会话切换、消息输入框焦点、表情/截图/附件工具栏响应",
                        {"会话列表焦点导航", "输入框焦点与清除", "表情面板开闭", "附件工具栏按钮响应", "窗口最小化与恢复无花屏"},
                        {"聊天 > 表情", "聊天 > 历史消息"},
                        {"Tab", "Escape"}),
                makeMod("NET_SERVICE", "网络连通与伴随服务监控", CategoryId::Network,
                        "网络状态监测、伴随进程存活、内存与CPU稳态及干净退出",
                        {"伴随进程存活检查", "稳态内存观测", "高频界面切换无闪屏卡顿", "正常退出无僵尸残留"},
                        {"主菜单 > 关于"},
                        {"Escape"})
            }
        }
    };
    return kCatalog;
}

QList<ProductDocModule> universalGenericModules() {
    return {
        makeMod("GEN_RENDER", "通用窗口渲染与首屏完整性", CategoryId::Render,
                "主窗口首屏绘制、非白屏/黑屏、客户区重绘及视觉稳定性",
                {"主窗口首屏完整渲染", "窗口激活后二次帧稳定性", "工具栏与菜单区域视觉完整", "空闲后重绘无黑屏花屏"},
                {"主窗口 > 客户区", "主窗口 > 菜单栏"},
                {}),
        makeMod("GEN_MENU", "通用标准菜单栏与快捷键探测", CategoryId::Interaction,
                "Alt+F/E/V/H 标准菜单开闭与 Esc 逃生回退，验证消息循环正常",
                {"Alt+F 文件菜单开闭探针", "Alt+E 编辑菜单开闭探针", "Alt+V 视图菜单开闭探针", "Alt+H 帮助菜单开闭探针", "F10 菜单焦点激活与取消"},
                {"文件", "编辑", "视图", "帮助"},
                {"Alt+F", "Alt+E", "Alt+V", "Alt+H", "F10"}),
        makeMod("GEN_FOCUS", "通用键盘焦点流转与导航", CategoryId::Interaction,
                "Tab/Shift+Tab/方向键焦点切换、F1/Esc 对话框恢复与响应性",
                {"Tab 顺序焦点流转", "Shift+Tab 反向焦点流转", "方向键列表/选项导航", "多重 Escape 弹窗安全逃生", "窗口持续响应性核验"},
                {"主窗口 > 控件焦点环"},
                {"Tab", "Shift+Tab", "Down", "Up", "Escape"}),
        makeMod("GEN_EDIT", "通用文本编辑与剪贴板交互", CategoryId::Interaction,
                "Ctrl+A/Ctrl+C/Ctrl+Z/Ctrl+Y 通用编辑快捷键无崩溃与窗口响应",
                {"全选快捷键(Ctrl+A)安全响应", "复制快捷键(Ctrl+C)安全响应", "撤销快捷键(Ctrl+Z)安全响应", "重做快捷键(Ctrl+Y)安全响应"},
                {"编辑 > 全选", "编辑 > 复制", "编辑 > 撤销", "编辑 > 重做"},
                {"Ctrl+A", "Ctrl+C", "Ctrl+Z", "Ctrl+Y"}),
        makeMod("GEN_SERVICE", "通用进程健康与伴随服务校验", CategoryId::Service,
                "主进程与子进程树存活、无异常退出、无崩溃转储",
                {"操作后进程树快照核验", "短暂静置后进程存活复检", "连续交互后业务进程存活"},
                {"系统 > 进程树"},
                {}),
        makeMod("GEN_STABILITY", "通用内存/CPU 稳态与异常恢复", CategoryId::Lifecycle,
                "重复交互后的主窗口 ANR 探测、内存稳定性与安全恢复",
                {"高频按键后主窗口响应探测", "交互期内存无 OOM 崩溃", "持续操作后首帧非空白复检"},
                {"系统 > 稳态监控"},
                {"Escape"})
    };
}

QStringList parseShortcutKeys(const QString &shortcut) {
    QStringList out;
    const QString cleaned = shortcut.trimmed();
    if (cleaned.isEmpty()) return out;
    static const QSet<QString> kValid = {
        QStringLiteral("Alt"), QStringLiteral("Ctrl"), QStringLiteral("Shift"), QStringLiteral("Super"),
        QStringLiteral("Escape"), QStringLiteral("Return"), QStringLiteral("Tab"), QStringLiteral("Space"),
        QStringLiteral("Backspace"), QStringLiteral("Delete"), QStringLiteral("Up"), QStringLiteral("Down"),
        QStringLiteral("Left"), QStringLiteral("Right"), QStringLiteral("Home"), QStringLiteral("End"),
        QStringLiteral("PageUp"), QStringLiteral("PageDown"),
        QStringLiteral("F1"), QStringLiteral("F2"), QStringLiteral("F3"), QStringLiteral("F4"),
        QStringLiteral("F5"), QStringLiteral("F6"), QStringLiteral("F7"), QStringLiteral("F8"),
        QStringLiteral("F9"), QStringLiteral("F10"), QStringLiteral("F11"), QStringLiteral("F12"),
    };
    const QStringList parts = cleaned.split(QLatin1Char('+'), wv::kSkipEmptyParts);
    for (QString p : parts) {
        p = p.trimmed();
        if (p.compare(QLatin1String("Control"), Qt::CaseInsensitive) == 0
            || p.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0) {
            out.append(QStringLiteral("Ctrl"));
            continue;
        }
        if (p.compare(QLatin1String("Esc"), Qt::CaseInsensitive) == 0
            || p.compare(QLatin1String("Escape"), Qt::CaseInsensitive) == 0) {
            out.append(QStringLiteral("Escape"));
            continue;
        }
        if (p.compare(QLatin1String("Enter"), Qt::CaseInsensitive) == 0
            || p.compare(QLatin1String("Return"), Qt::CaseInsensitive) == 0) {
            out.append(QStringLiteral("Return"));
            continue;
        }
        if (p.size() == 1 && (p[0].isLetterOrNumber())) {
            out.append(p.toUpper());
            continue;
        }
        for (const QString &vk : kValid) {
            if (p.compare(vk, Qt::CaseInsensitive) == 0) {
                out.append(vk);
                break;
            }
        }
    }
    return out;
}

QString stableHash6(const QString &seed) {
    return QString::fromLatin1(QCryptographicHash::hash(seed.toUtf8(), QCryptographicHash::Sha256).toHex().left(6)).toUpper();
}

QString sanitizeCaseId(const QString &raw, const QString &fallbackPrefix, const QString &seed) {
    QString id = raw.trimmed().toUpper();
    id.replace(QRegularExpression(QStringLiteral("[^A-Z0-9_-]+")), QStringLiteral("-"));
    id.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
    if (id.isEmpty() || id.startsWith(QLatin1String("BASE-"))) {
        id = QStringLiteral("TC-%1-%2").arg(fallbackPrefix, stableHash6(seed));
    }
    if (id.size() > 42) id = id.left(42);
    return id;
}

QString makeUniqueCaseId(const QString &desired, QSet<QString> &usedIds) {
    if (!usedIds.contains(desired)) {
        usedIds.insert(desired);
        return desired;
    }
    for (int i = 2; i < 10000; ++i) {
        const QString cand = QStringLiteral("%1-%2").arg(desired).arg(i);
        if (!usedIds.contains(cand)) {
            usedIds.insert(cand);
            return cand;
        }
    }
    return desired;
}

QJsonObject makeStepObj(const QString &id, const QString &action, const QJsonObject &extra = {}) {
    QJsonObject o = extra;
    o.insert(QStringLiteral("id"), id);
    o.insert(QStringLiteral("action"), action);
    return o;
}

bool isWindowClosingShortcut(const QStringList &keys) {
    if (keys.size() < 2) return false;
    bool hasAlt = false, hasCtrl = false, hasF4 = false, hasQ = false, hasW = false;
    for (const QString &k : keys) {
        if (k.compare(QLatin1String("Alt"), Qt::CaseInsensitive) == 0) hasAlt = true;
        else if (k.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0) hasCtrl = true;
        else if (k.compare(QLatin1String("F4"), Qt::CaseInsensitive) == 0) hasF4 = true;
        else if (k.compare(QLatin1String("Q"), Qt::CaseInsensitive) == 0) hasQ = true;
        else if (k.compare(QLatin1String("W"), Qt::CaseInsensitive) == 0) hasW = true;
    }
    return (hasAlt && hasF4) || (hasCtrl && hasQ) || (hasCtrl && hasW) || (hasCtrl && hasF4);
}

// Normalizes AI-proposed case JSON so minor omitted boilerplate fields do not cause false drops,
// while still enforcing strict PlanCompiler::parseCaseJson(&registry) validation afterwards.
bool parseNormalizedAiCase(const QJsonObject &rawObj,
                           const QString &moduleTag,
                           CategoryId defaultCat,
                           Intensity planIntensity,
                           const ActionRegistry &registry,
                           QSet<QString> &usedIds,
                           QSet<QString> &usedNames,
                           TestCaseSpec *specOut) {
    if (!specOut) return false;
    QJsonObject co = rawObj;

    const QString name = co.value(QLatin1String("name")).toString().trimmed();
    if (name.isEmpty()) return false;
    const QString normNameKey = name.toLower();
    if (usedNames.contains(normNameKey)) return false;

    const QString rawId = co.value(QLatin1String("case_id")).toString();
    const QString cleanId = makeUniqueCaseId(sanitizeCaseId(rawId, moduleTag, moduleTag + QLatin1Char('|') + name), usedIds);
    co.insert(QStringLiteral("case_id"), cleanId);
    co.insert(QStringLiteral("name"), name);

    if (co.value(QLatin1String("category_id")).toString().trimmed().isEmpty()) {
        co.insert(QStringLiteral("category_id"), toString(defaultCat));
    }
    if (co.value(QLatin1String("severity")).toString().trimmed().isEmpty()) {
        co.insert(QStringLiteral("severity"), QStringLiteral("P2"));
    }
    if (!co.contains(QLatin1String("required"))) {
        co.insert(QStringLiteral("required"), false);
    }
    co.insert(QStringLiteral("source"), QStringLiteral("AI_PLANNED"));
    if (planIntensity == Intensity::Low || !co.contains(QLatin1String("intensity"))) {
        co.insert(QStringLiteral("intensity"), QStringLiteral("LOW"));
        co.remove(QStringLiteral("stress_profile"));
    } else if (co.value(QLatin1String("intensity")).toString().toUpper() == QLatin1String("HIGH")
               && !co.contains(QLatin1String("stress_profile"))) {
        co.insert(QStringLiteral("intensity"), QStringLiteral("LOW"));
    }
    if (!co.value(QLatin1String("depends_on")).isArray() || co.value(QLatin1String("depends_on")).toArray().isEmpty()) {
        co.insert(QStringLiteral("depends_on"), QJsonArray{QStringLiteral("BASE-02")});
    }
    if (!co.value(QLatin1String("platforms")).isArray() || co.value(QLatin1String("platforms")).toArray().isEmpty()) {
        co.insert(QStringLiteral("platforms"), QJsonArray{QStringLiteral("WINE"), QStringLiteral("WINDOWS")});
    }
    if (!co.value(QLatin1String("preconditions")).isArray() || co.value(QLatin1String("preconditions")).toArray().isEmpty()) {
        co.insert(QStringLiteral("preconditions"), QJsonArray{QStringLiteral("APP_BUSINESS_READY")});
    }

    QJsonArray steps = co.value(QLatin1String("steps")).toArray();
    bool hasAssertion = false;
    QSet<QString> inferredCaps;
    QJsonArray sanitizedSteps;
    int stepNum = 1;
    for (const QJsonValue &sv : steps) {
        if (!sv.isObject()) continue;
        QJsonObject so = sv.toObject();
        const QString act = so.value(QLatin1String("action")).toString().trimmed();
        const ActionSpec *def = registry.find(act);
        if (!def || !def->implemented) continue;
        // Never allow AI-planned cases to mutate sandbox/launch/exit lifecycle directly
        if (act == QLatin1String("prepare_sandbox")
            || act == QLatin1String("launch_original_entry")
            || act == QLatin1String("request_graceful_exit")
            || act == QLatin1String("assert_clean_exit_and_zero_zombies")) {
            continue;
        }
        // Guard hotkey keys validity & forbid window-closing shortcuts (Alt+F4, Ctrl+Q, Ctrl+W, Ctrl+F4) in AI cases
        if (act == QLatin1String("hotkey")) {
            QStringList rawKeys = fromJsonStrArr(so.value(QLatin1String("keys")).toArray());
            QStringList fixedKeys;
            for (const QString &rk : rawKeys) {
                fixedKeys.append(parseShortcutKeys(rk));
            }
            if (fixedKeys.isEmpty() || isWindowClosingShortcut(fixedKeys)) {
                usedIds.remove(cleanId);
                return false;
            }
            so.insert(QStringLiteral("keys"), toJsonStrArr(fixedKeys));
        }
        if (so.value(QLatin1String("id")).toString().trimmed().isEmpty()) {
            so.insert(QStringLiteral("id"), QStringLiteral("s%1").arg(stepNum));
        }
        ++stepNum;
        if (def->isAssertion) hasAssertion = true;
        for (const QString &cap : def->requiredCapabilities) inferredCaps.insert(cap);
        sanitizedSteps.append(so);
    }

    // Item #6: NEVER synthesize fake health-only [capture_frame, assert_frame_not_blank] cases!
    // Attach require_observable_effect=true to primary interactive steps when missing an explicit business assertion,
    // and mark un-assertable / empty cases at planning time (NO_BUSINESS_ASSERTION_DESIGN).
    int lastPrimaryInteractiveIdx = -1;
    bool hasExplicitBizAssert = false;
    for (int i = 0; i < sanitizedSteps.size(); ++i) {
        const QJsonObject so = sanitizedSteps[i].toObject();
        const QString act = so.value(QLatin1String("action")).toString();
        if (act == QLatin1String("assert_document_contains_token")
            || act == QLatin1String("assert_file_nonempty")
            || act == QLatin1String("assert_visual_match")
            || act == QLatin1String("assert_menu_state")
            || act == QLatin1String("assert_mock_http_hit")
            || act == QLatin1String("assert_download_sha256")
            || act == QLatin1String("save_document_to_task_dir")
            || act == QLatin1String("close_and_reopen_document")
            || act == QLatin1String("export_secondary_format")
            || act == QLatin1String("stress_hotkey_burst")
            || act == QLatin1String("stress_approved_controls")) {
            hasExplicitBizAssert = true;
        }
        if (act == QLatin1String("click") || act == QLatin1String("type_text") || act == QLatin1String("type_unique_token")) {
            lastPrimaryInteractiveIdx = i;
            if (so.value(QLatin1String("require_observable_effect")).toBool(false)
                || so.value(QLatin1String("expect_title_change")).toBool(false)
                || !so.value(QLatin1String("expected_title_regex")).toString().isEmpty()) {
                hasExplicitBizAssert = true;
            }
        } else if (act == QLatin1String("hotkey")) {
            const QStringList ks = fromJsonStrArr(so.value(QLatin1String("keys")).toArray());
            const bool isEsc = (ks.size() == 1 && ks.first().compare(QLatin1String("Escape"), Qt::CaseInsensitive) == 0);
            if (!isEsc) {
                lastPrimaryInteractiveIdx = i;
                if (so.value(QLatin1String("require_observable_effect")).toBool(false)
                    || so.value(QLatin1String("expect_title_change")).toBool(false)
                    || !so.value(QLatin1String("expected_title_regex")).toString().isEmpty()) {
                    hasExplicitBizAssert = true;
                }
            }
        }
    }

    bool flaggedMissingBizAssertion = false;
    if (sanitizedSteps.isEmpty()) {
        // Keep minimal valid placeholder step so schema validation succeeds, but explicitly flag planNotSupported!
        sanitizedSteps.append(makeStepObj(QStringLiteral("s1"), QStringLiteral("capture_frame"),
                                          QJsonObject{{"tag", cleanId.toLower()}, {"timeout_ms", 4000}}));
        inferredCaps.insert(QStringLiteral("display_capture"));
        flaggedMissingBizAssertion = true;
    } else if (!hasExplicitBizAssert) {
        if (lastPrimaryInteractiveIdx >= 0) {
            QJsonObject targetStep = sanitizedSteps[lastPrimaryInteractiveIdx].toObject();
            targetStep.insert(QStringLiteral("require_observable_effect"), true);
            sanitizedSteps[lastPrimaryInteractiveIdx] = targetStep;
            hasExplicitBizAssert = true;
            hasAssertion = true;
        } else {
            flaggedMissingBizAssertion = true;
        }
    }

    if (!hasAssertion && !flaggedMissingBizAssertion) {
        sanitizedSteps.append(makeStepObj(QStringLiteral("s%1").arg(stepNum), QStringLiteral("assert_frame_not_blank"),
                                          QJsonObject{{"timeout_ms", 3000}}));
        inferredCaps.insert(QStringLiteral("display_capture"));
    }

    co.insert(QStringLiteral("steps"), sanitizedSteps);
    QJsonArray reqCaps = co.value(QLatin1String("requires")).toArray();
    for (const QJsonValue &cv : reqCaps) {
        const QString cs = cv.toString().trimmed();
        if (!cs.isEmpty()) inferredCaps.insert(cs);
    }
    QStringList capList = inferredCaps.values();
    capList.sort();
    co.insert(QStringLiteral("requires"), toJsonStrArr(capList));

    TestCaseSpec parsed;
    QList<ValidationError> errs;
    if (!PlanCompiler::parseCaseJson(co, &parsed, &errs, &registry)) {
        usedIds.remove(cleanId);
        return false;
    }
    if (flaggedMissingBizAssertion) {
        parsed.planNotSupported = true;
        parsed.planNotSupportedReason = QStringLiteral("NO_BUSINESS_ASSERTION_DESIGN");
        parsed.planNotSupportedAttribution = FailureAttribution::TestDesign;
        parsed.planNotSupportedDetail = QStringLiteral("Case lacks interactive step or attachable business assertion at planning time");
    }
    usedNames.insert(normNameKey);
    *specOut = parsed;
    return true;
}

QList<TestCaseSpec> synthesizeDocDerivedCasesForModule(const ProductDocModule &mod,
                                                       const QString &softwareName,
                                                       int neededCount,
                                                       Intensity planIntensity,
                                                       const ActionRegistry &registry,
                                                       QSet<QString> &usedIds,
                                                       QSet<QString> &usedNames) {
    QList<TestCaseSpec> out;
    if (neededCount <= 0) return out;

    const QString tag = mod.moduleId.isEmpty() ? QStringLiteral("MOD") : mod.moduleId.toUpper().left(10);

    auto isFormattingOrEditShortcut = [](const QStringList &keys) -> bool {
        if (keys.size() != 2 || keys[0].compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) != 0) return false;
        static const QSet<QString> kFormatKeys = {
            QStringLiteral("B"), QStringLiteral("I"), QStringLiteral("U"),
            QStringLiteral("E"), QStringLiteral("L"), QStringLiteral("R"),
            QStringLiteral("J"), QStringLiteral("Z"), QStringLiteral("Y"),
            QStringLiteral("C"), QStringLiteral("V"), QStringLiteral("X"),
            QStringLiteral("A"),
        };
        return kFormatKeys.contains(keys[1].toUpper());
    };

    auto tryAddCase = [&](const QString &title,
                          CategoryId cat,
                          const QString &sev,
                          const QJsonArray &steps) {
        if (out.size() >= neededCount) return;
        QJsonObject co{
            {"case_id", QStringLiteral("TC-DOC-%1-%2").arg(tag, stableHash6(mod.moduleId + QLatin1Char('|') + title))},
            {"name", title},
            {"category_id", toString(cat)},
            {"severity", sev},
            {"required", false},
            {"intensity", QStringLiteral("LOW")},
            {"source", QStringLiteral("AI_PLANNED")},
            {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
            {"platforms", QJsonArray{QStringLiteral("WINE"), QStringLiteral("WINDOWS")}},
            {"preconditions", QJsonArray{QStringLiteral("APP_BUSINESS_READY")}},
            {"steps", steps},
        };
        TestCaseSpec spec;
        if (parseNormalizedAiCase(co, tag, cat, planIntensity, registry, usedIds, usedNames, &spec)) {
            out.append(spec);
        }
    };

    // 1. Menu/ribbon path-grounded semantic cases WITH require_observable_effect=true on the leaf action!
    for (int i = 0; i < mod.menuPaths.size() && out.size() < neededCount; ++i) {
        const QString path = mod.menuPaths[i].trimmed();
        if (path.isEmpty()) continue;
        const QStringList segs = path.split(QStringLiteral(">"), wv::kSkipEmptyParts);
        QJsonArray steps;
        int sid = 1;
        for (int s = 0; s < segs.size(); ++s) {
            const QString seg = segs[s].trimmed();
            if (seg.isEmpty()) continue;
            QString prefixPath;
            for (int k = 0; k < s; ++k) {
                if (!prefixPath.isEmpty()) prefixPath += QStringLiteral(" > ");
                prefixPath += segs[k].trimmed();
            }
            QJsonObject clk{
                {"button", 1},
                {"target_name", seg},
                {"timeout_ms", 4000},
            };
            if (!prefixPath.isEmpty()) {
                clk.insert(QStringLiteral("target_path"), prefixPath + QStringLiteral(" > ") + seg);
            }
            if (s == segs.size() - 1) {
                clk.insert(QStringLiteral("require_observable_effect"), true);
            }
            steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("click"), clk));
        }
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("capture_frame"),
                                 QJsonObject{{"tag", QStringLiteral("doc_%1_path_%2").arg(tag.toLower()).arg(i + 1)}, {"timeout_ms", 4000}}));
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("hotkey"),
                                 QJsonObject{{"target_window", QStringLiteral("main")}, {"keys", QJsonArray{QStringLiteral("Escape")}}, {"timeout_ms", 2500}}));
        tryAddCase(QStringLiteral("[%1] 菜单路径功能验证：%2").arg(mod.moduleName, path),
                   mod.defaultCategory,
                   (i < 2) ? QStringLiteral("P1") : QStringLiteral("P2"),
                   steps);
    }

    // 2. Shortcut-grounded functional cases WITH real business assertion (require_observable_effect=true + prerequisite text for edit/format keys!)
    for (int i = 0; i < mod.shortcuts.size() && out.size() < neededCount; ++i) {
        const QString sc = mod.shortcuts[i].trimmed();
        const QStringList keys = parseShortcutKeys(sc);
        if (keys.isEmpty()) continue;
        QJsonArray steps;
        int sid = 1;
        if (isFormattingOrEditShortcut(keys)) {
            steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("type_text"),
                                     QJsonObject{{"text", QStringLiteral("WV格式验证%1").arg(i + 1)},
                                                 {"require_observable_effect", true},
                                                 {"timeout_ms", 4000}}));
            steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("hotkey"),
                                     QJsonObject{{"target_window", QStringLiteral("main")},
                                                 {"keys", QJsonArray{QStringLiteral("Shift"), QStringLiteral("Home")}},
                                                 {"timeout_ms", 2500}}));
        }
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("hotkey"),
                                 QJsonObject{{"target_window", QStringLiteral("main")},
                                             {"keys", toJsonStrArr(keys)},
                                             {"require_observable_effect", true},
                                             {"timeout_ms", 3000}}));
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("capture_frame"),
                                 QJsonObject{{"tag", QStringLiteral("doc_%1_key_%2").arg(tag.toLower()).arg(i + 1)}, {"timeout_ms", 4000}}));
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("hotkey"),
                                 QJsonObject{{"target_window", QStringLiteral("main")}, {"keys", QJsonArray{QStringLiteral("Escape")}}, {"timeout_ms", 2500}}));
        steps.append(makeStepObj(QStringLiteral("s%1").arg(sid++), QStringLiteral("assert_business_process_alive"),
                                 QJsonObject{{"timeout_ms", 3000}}));
        tryAddCase(QStringLiteral("[%1] 快捷键响应与恢复校验：%2").arg(mod.moduleName, sc),
                   CategoryId::Interaction,
                   QStringLiteral("P1"),
                   steps);
    }

    // 3. Feature-specification test cases: NEVER emit zero-action health-only cases!
    // Attach real edit/undo-redo interaction with require_observable_effect=true, or flag un-mappable specs at planning time.
    for (int i = 0; i < mod.subFeatures.size() && out.size() < neededCount; ++i) {
        const QString feat = mod.subFeatures[i].trimmed();
        if (feat.isEmpty()) continue;

        // Companion interactive edit + undo/redo boundary case WITH prerequisite text input & observable effect assertion
        QJsonArray undoSteps;
        undoSteps.append(makeStepObj(QStringLiteral("s1"), QStringLiteral("type_text"),
                                     QJsonObject{{"text", QStringLiteral("WV-%1-%2").arg(tag).arg(i + 1)},
                                                 {"require_observable_effect", true},
                                                 {"timeout_ms", 4000}}));
        undoSteps.append(makeStepObj(QStringLiteral("s2"), QStringLiteral("hotkey"),
                                     QJsonObject{{"target_window", QStringLiteral("main")},
                                                 {"keys", QJsonArray{QStringLiteral("Ctrl"), QStringLiteral("Z")}},
                                                 {"require_observable_effect", true},
                                                 {"timeout_ms", 2500}}));
        undoSteps.append(makeStepObj(QStringLiteral("s3"), QStringLiteral("hotkey"),
                                     QJsonObject{{"target_window", QStringLiteral("main")},
                                                 {"keys", QJsonArray{QStringLiteral("Ctrl"), QStringLiteral("Y")}},
                                                 {"require_observable_effect", true},
                                                 {"timeout_ms", 2500}}));
        undoSteps.append(makeStepObj(QStringLiteral("s4"), QStringLiteral("assert_business_process_alive"),
                                     QJsonObject{{"timeout_ms", 3000}}));
        tryAddCase(QStringLiteral("[%1] 编辑与撤销/重做验证：%2（%3）").arg(mod.moduleName, feat, softwareName),
                   CategoryId::Interaction,
                   (i < 2) ? QStringLiteral("P1") : QStringLiteral("P2"),
                   undoSteps);

        // If additional quota needed and module has no interactive recipe for this abstract feature,
        // emit it explicitly marked planNotSupported (NO_BUSINESS_ASSERTION_DESIGN) rather than a fake health-only case!
        if (out.size() < neededCount) {
            QJsonArray placeholderSteps;
            placeholderSteps.append(makeStepObj(QStringLiteral("s1"), QStringLiteral("capture_frame"),
                                                QJsonObject{{"tag", QStringLiteral("doc_%1_feat_%2").arg(tag.toLower()).arg(i + 1)}, {"timeout_ms", 4000}}));
            tryAddCase(QStringLiteral("[%1] 规格待补充断言：%2").arg(mod.moduleName, feat),
                       mod.defaultCategory,
                       QStringLiteral("P2"),
                       placeholderSteps);
        }
    }

    return out;
}

QString renderDefaultDocMarkdown(const SoftwareRecognition &rec, const QList<ProductDocModule> &modules) {
    QString md;
    md += QStringLiteral("# %1 %2 产品使用文档与测试功能矩阵\n\n")
              .arg(rec.canonicalName, rec.detectedVersion.isEmpty() ? QString() : rec.detectedVersion);
    md += QStringLiteral("- **识别类型**：%1（`%2`）\n")
              .arg(rec.isKnownMajorApp ? QStringLiteral("已知大型应用（全量文档驱动测试）") : QStringLiteral("未知应用（通用化测试框架）"),
                   rec.softwareFamily);
    md += QStringLiteral("- **领域分类**：`%1` · **推荐模板**：`%2`\n")
              .arg(rec.domainCategory, rec.recommendedProfileId);
    if (!rec.matchedSignals.isEmpty()) {
        md += QStringLiteral("- **识别依据**：%1\n").arg(rec.matchedSignals.join(QStringLiteral(", ")));
    }
    md += QStringLiteral("\n## 功能模块清单（共 %1 个模块）\n\n").arg(modules.size());
    for (int i = 0; i < modules.size(); ++i) {
        const auto &m = modules[i];
        md += QStringLiteral("### %1. %2 (`%3`)\n").arg(i + 1).arg(m.moduleName, toString(m.defaultCategory));
        if (!m.summary.isEmpty()) md += QStringLiteral("- 概述：%1\n").arg(m.summary);
        if (!m.subFeatures.isEmpty()) md += QStringLiteral("- 功能点：%1\n").arg(m.subFeatures.join(QStringLiteral("；")));
        if (!m.menuPaths.isEmpty()) md += QStringLiteral("- 菜单与按钮子项路径：%1\n").arg(m.menuPaths.join(QStringLiteral(" | ")));
        if (!m.shortcuts.isEmpty()) md += QStringLiteral("- 常用快捷键：%1\n").arg(m.shortcuts.join(QStringLiteral(", ")));
        md += QLatin1Char('\n');
    }
    return md;
}

CategoryId parseCategoryOrDefault(const QString &raw, CategoryId def) {
    CategoryId c = def;
    if (parseCategoryId(raw, &c)) return c;
    const QString up = raw.toUpper();
    if (up.contains(QLatin1String("RENDER")) || up.contains(QLatin1String("VIEW"))) return CategoryId::Render;
    if (up.contains(QLatin1String("NET"))) return CategoryId::Network;
    if (up.contains(QLatin1String("SERVICE"))) return CategoryId::Service;
    if (up.contains(QLatin1String("STRESS"))) return CategoryId::Stress;
    if (up.contains(QLatin1String("LIFE"))) return CategoryId::Lifecycle;
    return def;
}

} // namespace

QJsonObject SoftwareRecognition::toJson() const {
    return QJsonObject{
        {"is_known_major_app", isKnownMajorApp},
        {"software_family", softwareFamily},
        {"canonical_name", canonicalName},
        {"detected_version", detectedVersion},
        {"domain_category", domainCategory},
        {"recommended_profile_id", recommendedProfileId},
        {"matched_signals", toJsonStrArr(matchedSignals)},
        {"default_modules", toJsonStrArr(defaultModules)},
    };
}

QJsonObject ProductDocModule::toJson() const {
    return QJsonObject{
        {"module_id", moduleId},
        {"module_name", moduleName},
        {"category_id", toString(defaultCategory)},
        {"summary", summary},
        {"sub_features", toJsonStrArr(subFeatures)},
        {"menu_paths", toJsonStrArr(menuPaths)},
        {"shortcuts", toJsonStrArr(shortcuts)},
    };
}

QJsonObject ProductDocOutline::toJson() const {
    QJsonArray mods;
    for (const auto &m : modules) mods.append(m.toJson());
    return QJsonObject{
        {"software_name", softwareName},
        {"version", version},
        {"source_mode", sourceMode},
        {"markdown_doc", markdownDoc},
        {"modules", mods},
    };
}

QJsonObject AiDialogueMessage::toJson() const {
    return QJsonObject{
        {"role", role},
        {"stage", stage},
        {"content", content},
        {"timestamp_iso", timestampIso},
    };
}

QJsonObject AiAuthoringResult::toJson() const {
    QJsonArray tx;
    for (const auto &m : transcript) tx.append(m.toJson());
    QJsonArray casesArr;
    for (const auto &c : authoredCases) casesArr.append(c.toJson());
    QJsonObject modCounts;
    for (auto it = casesByModule.constBegin(); it != casesByModule.constEnd(); ++it) {
        modCounts.insert(it.key(), it.value());
    }
    return QJsonObject{
        {"ok", ok},
        {"cancelled", cancelled},
        {"used_ai_dialogue", usedAiDialogue},
        {"recognition", recognition.toJson()},
        {"product_doc", productDoc.toJson()},
        {"transcript", tx},
        {"authored_cases_count", authoredCases.size()},
        {"ai_parsed_case_count", aiParsedCaseCount},
        {"doc_derived_case_count", docDerivedCaseCount},
        {"ai_calls_used", aiCallsUsed},
        {"cases_by_module", modCounts},
        {"summary", summary},
        {"error", error},
        {"cases", casesArr},
    };
}

SoftwareRecognition AppCaseAuthor::classifySoftware(const AppManifest &manifest,
                                                    const CandidateEntry &entry,
                                                    const QString &profileIdHint) {
    SoftwareRecognition rec;
    rec.isKnownMajorApp = false;
    rec.softwareFamily = QStringLiteral("unknown_generic");
    rec.domainCategory = QStringLiteral("unknown");
    rec.recommendedProfileId = profileIdHint.isEmpty() ? QStringLiteral("PROFILE_UTILITY_TOOL") : profileIdHint;

    const QString exeName = QFileInfo(entry.winEntryPath.isEmpty() ? entry.resolvedLauncher : entry.winEntryPath)
                                .fileName().toLower();
    const QString disp = entry.displayName.trimmed();
    const QString pkg = manifest.debPackage.trimmed();
    const QString peProd = entry.pe.productName.trimmed();
    const QString peDesc = entry.pe.fileDescription.trimmed();
    const QString regName = entry.registry.displayName.trimmed();

    rec.detectedVersion = !entry.pe.productVersion.isEmpty()
                              ? entry.pe.productVersion
                              : (!entry.registry.displayVersion.isEmpty() ? entry.registry.displayVersion : manifest.debVersion);

    const QString haystack = QStringList{exeName, disp, pkg, peProd, peDesc, regName, entry.desktopFile}
                                 .join(QLatin1Char(' '))
                                 .toLower();

    const KnownSoftwareDef *bestDef = nullptr;
    int bestScore = 0;
    QStringList bestSignals;

    auto matchesWordBounded = [](const QString &text, const QString &kw) -> bool {
        if (text.isEmpty() || kw.isEmpty()) return false;
        // Exact executable filename match when keyword ends with .exe
        if (kw.endsWith(QLatin1String(".exe"))) {
            const QRegularExpression exRx(
                QStringLiteral(R"((?:^|[^a-z0-9_])%1(?:$|[^a-z0-9_]))").arg(QRegularExpression::escape(kw)));
            return exRx.match(text).hasMatch();
        }
        // Check whether keyword is pure ASCII alphanumeric/space -> require token boundary to prevent false substring hits (e.g. widget vs edge/et)
        bool asciiOnly = true;
        for (const QChar ch : kw) {
            if (ch.unicode() > 127) { asciiOnly = false; break; }
        }
        if (asciiOnly) {
            const QRegularExpression rx(
                QStringLiteral(R"((?:^|[^a-z0-9])%1(?:$|[^a-z0-9]))").arg(QRegularExpression::escape(kw)));
            return rx.match(text).hasMatch();
        }
        return text.contains(kw);
    };

    for (const KnownSoftwareDef &def : knownCatalog()) {
        int score = 0;
        QStringList hits;
        for (const QString &kw : def.keywords) {
            const QString k = kw.toLower();
            if (!exeName.isEmpty() && (exeName == k || matchesWordBounded(exeName, k))) {
                score += 40;
                hits.append(QStringLiteral("exe:%1").arg(kw));
            } else if (matchesWordBounded(haystack, k)) {
                score += 25;
                hits.append(QStringLiteral("meta:%1").arg(kw));
            }
        }
        if (score > bestScore) {
            bestScore = score;
            bestDef = &def;
            bestSignals = hits;
        }
    }

    if (bestDef && bestScore >= 25) {
        rec.isKnownMajorApp = true;
        rec.softwareFamily = QString::fromLatin1(bestDef->family);
        rec.canonicalName = QString::fromLatin1(bestDef->canonicalName);
        rec.domainCategory = QString::fromLatin1(bestDef->domainCategory);
        rec.recommendedProfileId = QString::fromLatin1(bestDef->profileId);
        rec.matchedSignals = bestSignals;
        for (const auto &m : bestDef->modules) rec.defaultModules.append(m.moduleName);
        return rec;
    }

    // Unknown software -> generic universal profile
    rec.canonicalName = !disp.isEmpty() ? disp : (!pkg.isEmpty() ? pkg : QStringLiteral("Unknown Application"));
    for (const auto &m : universalGenericModules()) {
        rec.defaultModules.append(m.moduleName);
    }
    return rec;
}

QList<TestCaseSpec> AppCaseAuthor::buildUniversalCasesForUnknownApp(const CandidateEntry &entry,
                                                                    const TestPlan &basePlan,
                                                                    const ActionRegistry &registry,
                                                                    Intensity intensity) {
    QSet<QString> usedIds;
    QSet<QString> usedNames;
    for (const auto &c : basePlan.cases) {
        usedIds.insert(c.caseId);
        usedNames.insert(c.name.trimmed().toLower());
    }

    const QString appLabel = !entry.displayName.trimmed().isEmpty()
                                 ? entry.displayName.trimmed()
                                 : QStringLiteral("未知应用");

    QList<TestCaseSpec> out;
    const QList<ProductDocModule> mods = universalGenericModules();
    for (const auto &mod : mods) {
        const QList<TestCaseSpec> batch = synthesizeDocDerivedCasesForModule(
            mod, appLabel, 6, intensity, registry, usedIds, usedNames);
        out.append(batch);
    }
    return out;
}

AiAuthoringResult AppCaseAuthor::authorCasesWithAiDialogue(AiGateway *gateway,
                                                           const AppManifest &manifest,
                                                           const CandidateEntry &entry,
                                                           const TestPlan &basePlan,
                                                           const ActionRegistry &registry,
                                                           const AiAuthoringOptions &opts,
                                                           ProgressCallback onProgress,
                                                           const std::atomic<bool> *cancelFlag) {
    AiAuthoringResult result;
    auto isCancelled = [&]() -> bool {
        return cancelFlag && cancelFlag->load();
    };
    auto report = [&](int pct, const QString &stage, const QString &detail, int modDone, int modTotal) {
        if (!onProgress) return;
        AiAuthoringProgress p;
        p.percent = pct;
        p.stage = stage;
        p.detail = detail;
        p.modulesCompleted = modDone;
        p.modulesTotal = modTotal;
        p.casesAuthored = result.authoredCases.size();
        onProgress(p);
    };

    // 1. Classify known major software vs unknown generic software
    report(3, QStringLiteral("classify"), QStringLiteral("正在识别目标软件画像与知识库匹配..."), 0, 0);
    result.recognition = classifySoftware(manifest, entry, basePlan.appProfile);
    result.productDoc.softwareName = result.recognition.canonicalName;
    result.productDoc.version = result.recognition.detectedVersion;

    QSet<QString> usedIds;
    QSet<QString> usedNames;
    for (const auto &c : basePlan.cases) {
        usedIds.insert(c.caseId);
        usedNames.insert(c.name.trimmed().toLower());
    }

    // Load baseline module skeleton for the recognized family (or universal generic modules)
    QList<ProductDocModule> modules;
    if (result.recognition.isKnownMajorApp) {
        for (const auto &def : knownCatalog()) {
            if (result.recognition.softwareFamily == QLatin1String(def.family)) {
                modules = def.modules;
                break;
            }
        }
    }
    if (modules.isEmpty()) {
        modules = universalGenericModules();
    }

    const bool canUseAi = (gateway != nullptr && gateway->config().enabled && !gateway->isTextBudgetExhausted());
    const int targetMin = result.recognition.isKnownMajorApp
                              ? std::max(100, opts.targetMinCasesKnown)
                              : std::max(20, opts.targetMinCasesUnknown);

    if (!canUseAi) {
        result.usedAiDialogue = false;
        result.productDoc.sourceMode = QStringLiteral("universal_generic");
        result.productDoc.modules = modules;
        result.productDoc.markdownDoc = renderDefaultDocMarkdown(result.recognition, modules);
        result.transcript.append(AiDialogueMessage{
            QStringLiteral("system"),
            QStringLiteral("universal"),
            QStringLiteral("未启用 AI 模式：已针对「%1」启用通用化/内置结构化测试基线。")
                .arg(result.recognition.canonicalName),
            nowIso()
        });
        if (!result.recognition.isKnownMajorApp) {
            result.authoredCases = buildUniversalCasesForUnknownApp(entry, basePlan, registry, opts.intensity);
            for (auto &c : result.authoredCases) c.caseOrigin = QStringLiteral("doc_derived");
            result.docDerivedCaseCount = result.authoredCases.size();
        } else {
            const int perMod = std::max(4, (targetMin + modules.size() - 1) / std::max(1, modules.size()));
            for (int i = 0; i < modules.size(); ++i) {
                if (isCancelled()) {
                    result.cancelled = true;
                    result.error = QStringLiteral("CANCELLED");
                    return result;
                }
                auto batch = synthesizeDocDerivedCasesForModule(
                    modules[i], result.recognition.canonicalName, perMod, opts.intensity, registry, usedIds, usedNames);
                for (auto &c : batch) c.caseOrigin = QStringLiteral("doc_derived");
                result.authoredCases.append(batch);
                result.casesByModule[modules[i].moduleName] += batch.size();
                result.docDerivedCaseCount += batch.size();
                report(10 + (85 * (i + 1)) / std::max(1, modules.size()),
                       QStringLiteral("author_module"),
                       QStringLiteral("[%1/%2] %3（已生成 %4 条）")
                           .arg(i + 1).arg(modules.size()).arg(modules[i].moduleName).arg(result.authoredCases.size()),
                       i + 1, modules.size());
            }
        }
        result.ok = true;
        result.summary = QStringLiteral("已完成离线%1用例生成：共 %2 条")
                             .arg(result.recognition.isKnownMajorApp ? QStringLiteral("结构化") : QStringLiteral("通用化"))
                             .arg(result.authoredCases.size());
        report(100, QStringLiteral("done"), result.summary, modules.size(), modules.size());
        return result;
    }

    // 2. Built-In AI Dialogue Turn 1: Retrieve/Synthesize Product Usage Documentation & Module Map
    result.usedAiDialogue = true;
    result.productDoc.sourceMode = QStringLiteral("ai_dialogue");
    report(8, QStringLiteral("fetch_doc"),
           QStringLiteral("正在通过内置 AI 对话获取「%1 %2」的使用文档与全量功能模块...")
               .arg(result.recognition.canonicalName, result.recognition.detectedVersion),
           0, modules.size());

    const QJsonObject redactedManifest = PrivacyGuard::redactJson(manifest.toJson());
    const QString docSystemPrompt = QStringLiteral(
        "You are WineVerity Senior QA Architect. Output ONLY valid JSON with keys:\n"
        "\"product_doc_markdown\" (detailed Chinese usage manual covering all UI tabs, ribbon groups, dropdown sub-items like 插入列/插入行, dialogs, shortcuts, and Wine compatibility hotspots),\n"
        "\"modules\" (array of 8-14 module objects, each with: module_id, module_name, category_id [CAT_LIFECYCLE|CAT_INTERACTION|CAT_RENDER|CAT_NETWORK|CAT_SERVICE|CAT_STRESS], summary, sub_features [string array of 8+ concrete features], menu_paths [string array like \"插入 > 表格 > 插入列\"], shortcuts [string array like \"Ctrl+S\"]).");

    const QString docUserPrompt = result.recognition.isKnownMajorApp
        ? QStringLiteral("目标软件：%1 %2（已知大型软件，profile=%3）。\n"
                         "请先完整梳理该软件的使用文档与全部功能模块（至少覆盖 10-14 个核心模块，包含所有主要功能区、菜单、按钮子项如插入列/插入行/合并单元格/格式/导出PDF/快捷键等），"
                         "以便下一步分模块编写超过 %4 条全量自动化测试用例。\n"
                         "包静态特征：%5")
              .arg(result.recognition.canonicalName,
                   result.recognition.detectedVersion,
                   result.recognition.recommendedProfileId)
              .arg(targetMin)
              .arg(QString::fromUtf8(QJsonDocument(redactedManifest).toJson(QJsonDocument::Compact)).left(2500))
        : QStringLiteral("目标软件：%1 %2（未知桌面软件，profile=%3）。\n"
                         "请结合该软件的静态特征与通用 Windows/Wine 桌面规范，梳理其可能的功能模块与通用化测试方向（6-8 个模块：渲染、菜单、快捷键、交互、服务/网络、稳定性）。\n"
                         "包静态特征：%4")
              .arg(result.recognition.canonicalName,
                   result.recognition.detectedVersion,
                   result.recognition.recommendedProfileId)
              .arg(QString::fromUtf8(QJsonDocument(redactedManifest).toJson(QJsonDocument::Compact)).left(2500));

    result.transcript.append(AiDialogueMessage{QStringLiteral("user"), QStringLiteral("doc_retrieval"), docUserPrompt, nowIso()});

    if (isCancelled()) {
        result.cancelled = true;
        result.error = QStringLiteral("CANCELLED");
        return result;
    }

    const int beforeCalls = gateway->textCallsUsed();
    const AiRawResponse docResp = gateway->invokeTextDialogue(docSystemPrompt, docUserPrompt, cancelFlag);
    result.aiCallsUsed = gateway->textCallsUsed() - beforeCalls;

    if (isCancelled() || docResp.errorCode == QLatin1String("CANCELLED")) {
        result.cancelled = true;
        result.error = QStringLiteral("CANCELLED");
        return result;
    }

    bool docParsedFromAi = false;
    if (docResp.ok) {
        result.transcript.append(AiDialogueMessage{QStringLiteral("assistant"), QStringLiteral("doc_retrieval"), docResp.content, nowIso()});
        QJsonObject docObj;
        if (AiGateway::extractJsonObject(docResp.content, &docObj)) {
            const QString md = docObj.value(QLatin1String("product_doc_markdown")).toString().trimmed();
            if (!md.isEmpty()) {
                result.productDoc.markdownDoc = md;
            }
            const QJsonArray modArr = docObj.value(QLatin1String("modules")).toArray();
            QList<ProductDocModule> aiMods;
            for (int idx = 0; idx < modArr.size(); ++idx) {
                if (!modArr[idx].isObject()) continue;
                const QJsonObject mo = modArr[idx].toObject();
                ProductDocModule pm;
                pm.moduleId = mo.value(QLatin1String("module_id")).toString().trimmed();
                if (pm.moduleId.isEmpty()) pm.moduleId = QStringLiteral("MOD%1").arg(idx + 1);
                pm.moduleName = mo.value(QLatin1String("module_name")).toString().trimmed();
                if (pm.moduleName.isEmpty()) continue;
                pm.defaultCategory = parseCategoryOrDefault(mo.value(QLatin1String("category_id")).toString(), CategoryId::Interaction);
                pm.summary = mo.value(QLatin1String("summary")).toString().trimmed();
                pm.subFeatures = fromJsonStrArr(mo.value(QLatin1String("sub_features")).toArray());
                pm.menuPaths = fromJsonStrArr(mo.value(QLatin1String("menu_paths")).toArray());
                pm.shortcuts = fromJsonStrArr(mo.value(QLatin1String("shortcuts")).toArray());
                aiMods.append(pm);
            }
            if (!aiMods.isEmpty()) {
                // Merge AI-discovered modules with baseline catalog modules for known major software so nothing critical is missed
                if (result.recognition.isKnownMajorApp && aiMods.size() < 8) {
                    QSet<QString> seenNames;
                    for (const auto &am : aiMods) seenNames.insert(am.moduleName.toLower());
                    for (const auto &bm : modules) {
                        if (!seenNames.contains(bm.moduleName.toLower())) {
                            aiMods.append(bm);
                        }
                    }
                }
                modules = aiMods;
                docParsedFromAi = true;
            }
        }
    } else {
        result.transcript.append(AiDialogueMessage{
            QStringLiteral("system"),
            QStringLiteral("doc_retrieval"),
            QStringLiteral("AI 文档检索请求失败（%1: %2），使用内置知识骨架继续。").arg(docResp.errorCode, docResp.errorDetail),
            nowIso()
        });
    }

    result.productDoc.modules = modules;
    if (result.productDoc.markdownDoc.isEmpty()) {
        result.productDoc.markdownDoc = renderDefaultDocMarkdown(result.recognition, modules);
    }

    // 3. Built-In AI Dialogue Turn 2..N: Per-Module Sharded Full Case Authoring (avoids token truncation, reliably yields >= 100 cases!)
    const int modTotal = std::max(1, modules.size());
    const int perModuleQuota = std::max(
        opts.casesPerModule,
        (targetMin + modTotal - 1) / modTotal);

    const QString modSystemPrompt = QStringLiteral(
        "You are WineVerity Automated Test Case Author. Output ONLY valid JSON: {\"cases\":[...]}.\n"
        "Each case object MUST follow WineVerity v0.2 schema:\n"
        "{\"case_id\":\"TC-MOD-001\",\"name\":\"中文用例名称\",\"category_id\":\"CAT_INTERACTION|CAT_RENDER|CAT_LIFECYCLE|CAT_NETWORK|CAT_SERVICE|CAT_STRESS\","
        "\"severity\":\"P0|P1|P2|P3\",\"required\":false,\"intensity\":\"LOW\","
        "\"steps\":[{\"id\":\"s1\",\"action\":\"click|hotkey|type_text|capture_frame|assert_frame_not_blank|assert_window_responsive|assert_business_process_alive|assert_menu_state\","
        "...}]}.\n"
        "For click use target_name/target_path; for hotkey use keys array like [\"Ctrl\",\"S\"]; NEVER emit window-closing shortcuts (Alt+F4, Ctrl+Q, Ctrl+W, Ctrl+F4); every case MUST end with an assertion step (assert_frame_not_blank or assert_window_responsive or assert_business_process_alive).");

    for (int i = 0; i < modules.size(); ++i) {
        if (isCancelled()) {
            result.cancelled = true;
            result.error = QStringLiteral("CANCELLED");
            return result;
        }
        const ProductDocModule &mod = modules[i];
        const int pct = 15 + (80 * i) / modTotal;
        report(pct,
               QStringLiteral("author_module"),
               QStringLiteral("AI 正在编写模块 [%1/%2] %3（当前已累计 %4 条用例）...")
                   .arg(i + 1).arg(modTotal).arg(mod.moduleName).arg(result.authoredCases.size()),
               i, modTotal);

        int addedForThisMod = 0;
        if (!gateway->isTextBudgetExhausted() && (docResp.ok || i == 0)) {
            const QString modUserPrompt = QStringLiteral(
                "软件：%1 %2\n"
                "当前模块：%3（%4）\n"
                "模块概述：%5\n"
                "功能点：%6\n"
                "菜单与按钮子项路径：%7\n"
                "快捷键：%8\n"
                "请为该模块编写 %9 条细粒度、互不重复的自动化测试用例（覆盖每个菜单子项、功能操作、快捷键、渲染/响应校验及撤销恢复边界），只输出 JSON {\"cases\":[...]}。")
                .arg(result.recognition.canonicalName,
                     result.recognition.detectedVersion,
                     mod.moduleName,
                     toString(mod.defaultCategory),
                     mod.summary,
                     mod.subFeatures.join(QStringLiteral("；")),
                     mod.menuPaths.join(QStringLiteral(" | ")),
                     mod.shortcuts.join(QStringLiteral(", ")))
                .arg(perModuleQuota);

            result.transcript.append(AiDialogueMessage{QStringLiteral("user"), QStringLiteral("module_authoring"), modUserPrompt, nowIso()});
            const AiRawResponse mResp = gateway->invokeTextDialogue(modSystemPrompt, modUserPrompt, cancelFlag);
            result.aiCallsUsed = gateway->textCallsUsed() - beforeCalls;

            if (isCancelled() || mResp.errorCode == QLatin1String("CANCELLED")) {
                result.cancelled = true;
                result.error = QStringLiteral("CANCELLED");
                return result;
            }
            if (mResp.ok) {
                result.transcript.append(AiDialogueMessage{QStringLiteral("assistant"), QStringLiteral("module_authoring"), mResp.content, nowIso()});
                QJsonObject mObj;
                if (AiGateway::extractJsonObject(mResp.content, &mObj)) {
                    QJsonArray cArr = mObj.value(QLatin1String("cases")).toArray();
                    if (cArr.isEmpty()) cArr = mObj.value(QLatin1String("candidate_cases")).toArray();
                    for (const QJsonValue &cv : cArr) {
                        if (!cv.isObject()) continue;
                        TestCaseSpec spec;
                        if (parseNormalizedAiCase(cv.toObject(),
                                                  mod.moduleId.isEmpty() ? QStringLiteral("AI") : mod.moduleId.toUpper().left(10),
                                                  mod.defaultCategory,
                                                  opts.intensity,
                                                  registry,
                                                  usedIds,
                                                  usedNames,
                                                  &spec)) {
                            bool destructive = false;
                            for (const auto &st : spec.steps) {
                                if (FailureAttributor::isSessionDestructiveAction(st.action, st.params)) {
                                    destructive = true;
                                    break;
                                }
                            }
                            if (destructive) continue;
                            spec.caseOrigin = QStringLiteral("ai_parsed");
                            result.authoredCases.append(spec);
                            result.aiParsedCaseCount += 1;
                            addedForThisMod += 1;
                        }
                    }
                }
            } else if (mResp.errorCode == QLatin1String("AI_UNAVAILABLE")
                       || mResp.errorCode == QLatin1String("AI_HTTP_ERROR")
                       || mResp.errorCode == QLatin1String("AI_BUDGET_EXHAUSTED")) {
                result.transcript.append(AiDialogueMessage{
                    QStringLiteral("system"),
                    QStringLiteral("module_authoring"),
                    QStringLiteral("模块「%1」AI 调用受限（%2: %3），使用已获取的产品文档规格自动补齐。")
                        .arg(mod.moduleName, mResp.errorCode, mResp.errorDetail),
                    nowIso()
                });
            }
        }

        // Compile remaining module specs from the retrieved Product Usage Document when AI response returned fewer items than quota
        if (opts.ensureMinimumCoverage && addedForThisMod < perModuleQuota) {
            const int gap = perModuleQuota - addedForThisMod;
            auto derived = synthesizeDocDerivedCasesForModule(
                mod, result.recognition.canonicalName, gap, opts.intensity, registry, usedIds, usedNames);
            for (auto &c : derived) c.caseOrigin = QStringLiteral("doc_derived");
            result.authoredCases.append(derived);
            result.docDerivedCaseCount += derived.size();
            addedForThisMod += derived.size();
        }
        result.casesByModule[mod.moduleName] += addedForThisMod;

        report(15 + (80 * (i + 1)) / modTotal,
               QStringLiteral("author_module"),
               QStringLiteral("已完成模块 [%1/%2] %3（累计 %4 条用例）")
                   .arg(i + 1).arg(modTotal).arg(mod.moduleName).arg(result.authoredCases.size()),
               i + 1, modTotal);
    }

    // Final guarantee for known large software (>= targetMin, default >= 100) if modules were unusually sparse
    if (opts.ensureMinimumCoverage && result.authoredCases.size() < targetMin) {
        const QList<ProductDocModule> extraMods = universalGenericModules();
        for (const auto &em : extraMods) {
            if (result.authoredCases.size() >= targetMin) break;
            const int need = targetMin - result.authoredCases.size();
            auto batch = synthesizeDocDerivedCasesForModule(
                em, result.recognition.canonicalName, need, opts.intensity, registry, usedIds, usedNames);
            for (auto &c : batch) c.caseOrigin = QStringLiteral("doc_derived");
            result.authoredCases.append(batch);
            result.docDerivedCaseCount += batch.size();
            result.casesByModule[em.moduleName] += batch.size();
        }
    }

    result.ok = !result.authoredCases.isEmpty();
    result.summary = QStringLiteral("内置 AI 对话完成（%1）：覆盖 %2 个模块，共生成 %3 条用例（AI 直接生成 %4 条 + 产品文档规格展开 %5 条，调用 AI %6 次）")
                         .arg(docParsedFromAi ? QStringLiteral("AI 实时获取产品文档") : QStringLiteral("AI 对话 + 内置文档骨架"))
                         .arg(modules.size())
                         .arg(result.authoredCases.size())
                         .arg(result.aiParsedCaseCount)
                         .arg(result.docDerivedCaseCount)
                         .arg(result.aiCallsUsed);
    report(100, QStringLiteral("done"), result.summary, modTotal, modTotal);
    return result;
}

bool AppCaseAuthor::continueDialogueRefine(AiGateway *gateway,
                                           const QString &userInstruction,
                                           const TestPlan &basePlan,
                                           const ActionRegistry &registry,
                                           AiAuthoringResult *stateInOut,
                                           QString *assistantReplyOut,
                                           int *addedCasesOut,
                                           const std::atomic<bool> *cancelFlag) {
    if (assistantReplyOut) assistantReplyOut->clear();
    if (addedCasesOut) *addedCasesOut = 0;
    if (!stateInOut) return false;
    const QString instr = userInstruction.trimmed();
    if (instr.isEmpty()) {
        if (assistantReplyOut) *assistantReplyOut = QStringLiteral("请输入需要补充或细化的测试要求。");
        return false;
    }
    if (!gateway || !gateway->config().enabled) {
        if (assistantReplyOut) *assistantReplyOut = QStringLiteral("AI 模式未开启，请先配置并启用 AI（如 DeepSeek API Key）。");
        return false;
    }

    QSet<QString> usedIds;
    QSet<QString> usedNames;
    for (const auto &c : basePlan.cases) {
        usedIds.insert(c.caseId);
        usedNames.insert(c.name.trimmed().toLower());
    }
    for (const auto &c : stateInOut->authoredCases) {
        usedIds.insert(c.caseId);
        usedNames.insert(c.name.trimmed().toLower());
    }

    const QString sysPrompt = QStringLiteral(
        "You are WineVerity Interactive AI QA Assistant. The user is refining an automated test suite.\n"
        "Output ONLY valid JSON: {\"reply\":\"中文回复说明新增了哪些场景\",\"cases\":[...WineVerity v0.2 TestCaseSpec objects...]}.\n"
        "Only use registered actions (click, hotkey, type_text, capture_frame, assert_frame_not_blank, assert_window_responsive, assert_business_process_alive, assert_menu_state).");

    const QString userPrompt = QStringLiteral(
        "当前软件：%1 %2（已有用例 %3 条）\n"
        "已有文档摘要：\n%4\n\n"
        "用户补充指令：%5\n"
        "请基于用户要求补充对应的高质量自动化测试用例，不要与已有用例重复。")
        .arg(stateInOut->recognition.canonicalName,
             stateInOut->recognition.detectedVersion)
        .arg(stateInOut->authoredCases.size())
        .arg(stateInOut->productDoc.markdownDoc.left(1800), instr);

    stateInOut->transcript.append(AiDialogueMessage{QStringLiteral("user"), QStringLiteral("user_refine"), instr, nowIso()});

    const int before = gateway->textCallsUsed();
    const AiRawResponse resp = gateway->invokeTextDialogue(sysPrompt, userPrompt, cancelFlag);
    stateInOut->aiCallsUsed += (gateway->textCallsUsed() - before);

    if (!resp.ok) {
        const QString errMsg = QStringLiteral("AI 对话请求失败（%1）：%2").arg(resp.errorCode, resp.errorDetail);
        stateInOut->transcript.append(AiDialogueMessage{QStringLiteral("system"), QStringLiteral("user_refine"), errMsg, nowIso()});
        if (assistantReplyOut) *assistantReplyOut = errMsg;
        return false;
    }

    QJsonObject obj;
    int added = 0;
    QString replyText;
    if (AiGateway::extractJsonObject(resp.content, &obj)) {
        replyText = obj.value(QLatin1String("reply")).toString().trimmed();
        QJsonArray arr = obj.value(QLatin1String("cases")).toArray();
        if (arr.isEmpty()) arr = obj.value(QLatin1String("candidate_cases")).toArray();
        for (const QJsonValue &v : arr) {
            if (!v.isObject()) continue;
            TestCaseSpec spec;
            if (parseNormalizedAiCase(v.toObject(), QStringLiteral("CHAT"), CategoryId::Interaction,
                                      basePlan.intensity, registry, usedIds, usedNames, &spec)) {
                stateInOut->authoredCases.append(spec);
                stateInOut->aiParsedCaseCount += 1;
                stateInOut->casesByModule[QStringLiteral("对话增补")] += 1;
                added += 1;
            }
        }
    } else {
        replyText = resp.content.trimmed();
    }

    if (replyText.isEmpty()) {
        replyText = QStringLiteral("已根据您的指令新增 %1 条自动化测试用例。").arg(added);
    } else if (added > 0) {
        replyText += QStringLiteral("\n\n（已自动校验并并入 %1 条新用例，当前累计 %2 条）")
                         .arg(added).arg(stateInOut->authoredCases.size());
    }

    stateInOut->transcript.append(AiDialogueMessage{QStringLiteral("assistant"), QStringLiteral("user_refine"), replyText, nowIso()});
    if (assistantReplyOut) *assistantReplyOut = replyText;
    if (addedCasesOut) *addedCasesOut = added;
    return true;
}

bool AppCaseAuthor::exportAuthoredArtifacts(const AiAuthoringResult &result,
                                            const QString &outputDir,
                                            QString *docPathOut,
                                            QString *casesJsonPathOut,
                                            QString *transcriptPathOut,
                                            QString *errorOut) {
    if (docPathOut) docPathOut->clear();
    if (casesJsonPathOut) casesJsonPathOut->clear();
    if (transcriptPathOut) transcriptPathOut->clear();
    if (errorOut) errorOut->clear();

    if (outputDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Output directory is empty");
        return false;
    }
    if (!QDir().mkpath(outputDir)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create output directory: %1").arg(outputDir);
        return false;
    }

    const QString docPath = outputDir + QStringLiteral("/ai_product_doc.md");
    {
        QFile f(docPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write product doc: %1").arg(f.errorString());
            return false;
        }
        const QByteArray bytes = result.productDoc.markdownDoc.toUtf8();
        if (f.write(bytes) != bytes.size() || !f.flush()) {
            if (errorOut) *errorOut = QStringLiteral("Incomplete write to product doc: %1").arg(f.errorString());
            return false;
        }
    }

    const QString casesPath = outputDir + QStringLiteral("/ai_planned_cases.json");
    {
        QJsonArray casesArr;
        for (const auto &c : result.authoredCases) casesArr.append(c.toJson());
        const QJsonObject profileObj{
            {"schema_version", QStringLiteral("0.2")},
            {"profile_id", QStringLiteral("AI_DOC_%1").arg(result.recognition.softwareFamily.toUpper())},
            {"display_name", QStringLiteral("%1 AI 文档全量测试用例").arg(result.recognition.canonicalName)},
            {"description", result.summary},
            {"default_lifecycle", QStringLiteral("GUI")},
            {"login_gate_hint", QStringLiteral("OPTIONAL")},
            {"recognition", result.recognition.toJson()},
            {"cases_count", result.authoredCases.size()},
            {"cases", casesArr},
        };
        QFile f(casesPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write authored cases JSON: %1").arg(f.errorString());
            return false;
        }
        const QByteArray bytes = QJsonDocument(profileObj).toJson(QJsonDocument::Indented);
        if (f.write(bytes) != bytes.size() || !f.flush()) {
            if (errorOut) *errorOut = QStringLiteral("Incomplete write to authored cases JSON: %1").arg(f.errorString());
            return false;
        }
    }

    const QString txPath = outputDir + QStringLiteral("/ai_dialogue_transcript.json");
    {
        QJsonArray txArr;
        for (const auto &m : result.transcript) txArr.append(m.toJson());
        const QJsonObject txObj{
            {"schema_version", QStringLiteral("0.2")},
            {"software_name", result.recognition.canonicalName},
            {"version", result.recognition.detectedVersion},
            {"messages", txArr},
        };
        QFile f(txPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write dialogue transcript: %1").arg(f.errorString());
            return false;
        }
        const QByteArray bytes = QJsonDocument(txObj).toJson(QJsonDocument::Indented);
        if (f.write(bytes) != bytes.size() || !f.flush()) {
            if (errorOut) *errorOut = QStringLiteral("Incomplete write to dialogue transcript: %1").arg(f.errorString());
            return false;
        }
    }

    if (docPathOut) *docPathOut = docPath;
    if (casesJsonPathOut) *casesJsonPathOut = casesPath;
    if (transcriptPathOut) *transcriptPathOut = txPath;
    return true;
}

} // namespace wv
