// Permissions Overview (Edit) - Qt5 sürümü. TS3'ün temasını kendiliğinden kullanır. moc gerekmez.
#include <QtWidgets>
#include <cstdlib>
#include <cstring>
#include "teamspeak/public_definitions.h"
#include "teamspeak/public_errors.h"
#include "teamspeak/public_rare_definitions.h"
#include "plugin_definitions.h"
#include "ts3_functions.h"

#define EXPORT extern "C" __declspec(dllexport)

static TS3Functions ts3;
static char* pluginID = nullptr;
static char rcList[128] = {}, rcEdit[128] = {}, rcIcons[128] = {};

// TS3 olayları farklı thread'den gelebilir: her şeyi arayüz thread'ine aktar
static QObject* ctx = nullptr;  // silinince bekleyen çağrılar da iptal olur
template <class F> static void ui(F f) { if (ctx) QMetaObject::invokeMethod(ctx, f, Qt::QueuedConnection); }
static QString str(const char* s) { return QString::fromUtf8(s ? s : ""); }

struct Val { bool has = false, hasGrant = false; int value = 0, neg = 0, skip = 0, grant = 0; };
typedef QMap<unsigned, Val> Perms;
typedef QMap<quint64, Perms> Owners;

class Window : public QDialog {
public:
    uint64 schid = 0, dbid = 0, channel = 0;
    QString nick, chName;
    QMap<unsigned, QPair<QString, QString>> names;  // id -> (ad, açıklama)
    QMap<quint64, QString> sg, cg;
    QMap<int, Owners> vals, pending;

    QLabel *title = new QLabel, *info = new QLabel;
    QLineEdit *filter = new QLineEdit, *value = new QLineEdit, *grant = new QLineEdit;
    QTreeWidget* tree = new QTreeWidget;
    QCheckBox* skip = new QCheckBox("Skip");
    QComboBox* mode = new QComboBox;
    QTimer timer;
    QSet<QString> open{ "sg", "cl", "ch" };
    bool building = false;
    QLabel* preview = new QLabel;
    QPointer<QListWidget> picker;
    QMap<unsigned, QIcon> icons;
    QSet<unsigned> requested;
    QString iconDir = QDir::tempPath() + "/ts3_po_icons";

    Window() {
        setWindowTitle("Permissions Overview");
        resize(660, 560);
        auto* v = new QVBoxLayout(this);
        auto row = [v]() { auto* h = new QHBoxLayout; v->addLayout(h); return h; };
        auto button = [this](QHBoxLayout* h, const QString& t, std::function<void()> f) {
            auto* b = new QPushButton(t);
            b->setAutoDefault(false);
            h->addWidget(b);
            connect(b, &QPushButton::clicked, this, f);
        };

        auto* top = row();
        title->setAlignment(Qt::AlignCenter);
        title->setTextFormat(Qt::PlainText);
        top->addWidget(title, 1);
        top->addWidget(new QLabel("Filter:"));
        top->addWidget(filter);

        tree->setHeaderLabels({ "Permission", "Value", "Skip", "Negated", "Grant" });
        tree->setAnimated(true);
        tree->setUniformRowHeights(true);
        tree->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        tree->header()->setStretchLastSection(false);
        tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < 5; i++) tree->setColumnWidth(i, 65);
        v->addWidget(tree, 1);

        auto* edit = row();
        for (auto p : { qMakePair(QString("Value"), value), qMakePair(QString("Grant"), grant) }) {
            edit->addWidget(new QLabel(p.first));
            p.second->setValidator(new QIntValidator(this));
            p.second->setMaximumWidth(70);
            edit->addWidget(p.second);
        }
        preview->setFixedSize(20, 20);
        preview->setScaledContents(true);
        edit->insertWidget(2, preview);
        value->installEventFilter(this);
        connect(value, &QLineEdit::textChanged, this, [this] { showPreview(); });
        connect(tree, &QTreeWidget::itemDoubleClicked, this, [this] { if (iconSelected()) openPicker(); });
        edit->addWidget(skip);
        button(edit, "Uygula", [this] { change(false); });
        button(edit, "Sil", [this] {
            if (QMessageBox::question(this, "Onay", "Seçili client yetkisi silinsin mi?") == QMessageBox::Yes) change(true);
        });
        edit->addWidget(info, 1);

        auto* bottom = row();
        button(bottom, "Reload", [this] { reload(); });
        button(bottom, "Export as Text", [this] { exportText(); });
        bottom->addStretch();
        mode->addItems({ "Show names", "Show descriptions" });
        bottom->addWidget(mode);
        bottom->addStretch();
        button(bottom, "Close", [this] { close(); });

        timer.setSingleShot(true);
        connect(&timer, &QTimer::timeout, this, [this] { fill(); });
        connect(filter, &QLineEdit::textChanged, this, [this] { timer.start(150); });
        connect(mode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { fill(); });
        connect(tree, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* i) {
            if (!building && filter->text().isEmpty()) open.insert(i->data(0, Qt::UserRole).toString());
        });
        connect(tree, &QTreeWidget::itemCollapsed, this, [this](QTreeWidgetItem* i) {
            if (!building && filter->text().isEmpty()) open.remove(i->data(0, Qt::UserRole).toString());
        });
        connect(tree, &QTreeWidget::itemClicked, this, [](QTreeWidgetItem* i) {
            if (i->childCount()) i->setExpanded(!i->isExpanded());
        });
        connect(tree, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* i) {
            unsigned id = i ? i->data(0, Qt::UserRole + 1).toUInt() : 0;
            if (building || !id) return;
            Val x = vals.value(1).value(dbid).value(id);
            value->setText(x.has ? QString::number(x.value) : "1");
            grant->setText(x.hasGrant ? QString::number(x.grant) : "");
            skip->setChecked(x.skip);
        });
        // b_ yetkilerindeki tik kutusu: tikli = 1, tiksiz = 0
        connect(tree, &QTreeWidget::itemChanged, this, [this](QTreeWidgetItem* i, int col) {
            if (building || col != 1 || !i->data(0, Qt::UserRole + 2).toBool()) return;
            unsigned id = i->data(0, Qt::UserRole + 1).toUInt();
            int val = i->checkState(1) == Qt::Checked ? 1 : 0;
            int sk = skip->isChecked();
            ts3.createReturnCode(pluginID, rcEdit, sizeof(rcEdit));
            if (ts3.requestClientAddPerm(schid, dbid, &id, &val, &sk, 1, rcEdit) != ERROR_ok) {
                info->setText("İstek gönderilemedi.");
                timer.start(50);  // tiki eski haline döndür
            }
        });
    }

    bool isIcon(unsigned id) { return names.value(id).first == "i_icon_id"; }
    bool iconSelected() {
        auto* c = tree->currentItem();
        return c && isIcon(c->data(0, Qt::UserRole + 1).toUInt());
    }

    bool picking = false;
    QSet<QWidget*> before;  // icon penceresinden önce açık olan pencereler

    // TS3'ün menüsündeki "View Icons" eylemini bulup tetikler
    bool openNative() {
        QAction* found = nullptr;
        for (QWidget* w : QApplication::topLevelWidgets())
            for (QAction* a : w->findChildren<QAction*>()) {
                QString t = a->text().remove('&');
                if (t.contains("icon", Qt::CaseInsensitive) && !a->menu() && (!found || t.contains("view", Qt::CaseInsensitive)))
                    found = a;
            }
        if (!found) return false;
        before.clear();
        for (QWidget* w : QApplication::topLevelWidgets()) if (w->isVisible()) before.insert(w);
        picking = true;
        qApp->installEventFilter(this);
        QPointer<QAction> action = found;
        QTimer::singleShot(0, this, [action] { if (action) action->trigger(); });
        return true;
    }

    // Açılan pencerede çift tıklanan öğeden icon numarasını okur
    bool pickFrom(QWidget* w, const QPoint& pos) {
        QStringList data;
        auto* view = qobject_cast<QAbstractItemView*>(w->parentWidget());
        if (view) {
            QModelIndex i = view->indexAt(pos);
            if (!i.isValid()) return false;
            for (int role : { int(Qt::UserRole), int(Qt::UserRole) + 1, int(Qt::ToolTipRole), int(Qt::DisplayRole), int(Qt::StatusTipRole) })
                data << i.data(role).toString();
        } else {
            data << w->toolTip() << w->objectName() << w->accessibleName();
        }
        QRegularExpression re("(?:icon_|^|ID\\D{0,3})(-?\\d{3,})", QRegularExpression::CaseInsensitiveOption);
        for (const QString& d : data) {
            auto m = re.match(d);
            if (!m.hasMatch()) continue;
            value->setText(QString::number((int)(quint32)m.captured(1).toLongLong()));
            picking = false;
            qApp->removeEventFilter(this);
            QPointer<QWidget> dialog = w->window();
            QTimer::singleShot(0, this, [this, dialog] { if (dialog) dialog->close(); raise(); activateWindow(); });
            return true;
        }
        info->setText(QString("Icon okunamadı: ") + w->metaObject()->className() + " [" + data.join(" | ") + "]");
        info->setTextInteractionFlags(Qt::TextSelectableByMouse);
        return false;
    }

    bool eventFilter(QObject* o, QEvent* e) override {
        if (picking && e->type() == QEvent::MouseButtonDblClick) {
            auto* w = qobject_cast<QWidget*>(o);
            if (w && w->window() != this && !before.contains(w->window())
                    && pickFrom(w, static_cast<QMouseEvent*>(e)->pos()))
                return true;
        }
        if (o == value && e->type() == QEvent::MouseButtonDblClick && iconSelected()) { openPicker(); return true; }
        return QDialog::eventFilter(o, e);
    }

    bool loadIcon(unsigned id) {
        QPixmap p;
        if (!p.load(iconDir + "/icon_" + QString::number(id))) return false;
        icons[id] = QIcon(p);
        return true;
    }

    // Önbellekte yoksa sunucudan indirir
    void fetchIcon(unsigned id) {
        if (!id || icons.contains(id) || requested.contains(id) || loadIcon(id)) return;
        requested.insert(id);
        QDir().mkpath(iconDir);
        anyID transfer;
        QByteArray file = "/icon_" + QByteArray::number(id), dir = QDir::toNativeSeparators(iconDir).toUtf8();
        ts3.requestFile(schid, 0, "", file.constData(), 1, 0, dir.constData(), &transfer, rcIcons);
    }

    void showPreview() {
        bool on = iconSelected();
        preview->setVisible(on);
        if (!on) return;
        unsigned id = (unsigned)value->text().toInt();
        fetchIcon(id);
        preview->setPixmap(icons.value(id).pixmap(20, 20));
    }

    void updateIcons() {
        for (QTreeWidgetItemIterator it(tree); *it; ++it)
            if (isIcon((*it)->data(0, Qt::UserRole + 1).toUInt()) && !(*it)->text(1).isEmpty()) {
                unsigned id = (unsigned)(*it)->text(1).toInt();
                fetchIcon(id);
                (*it)->setIcon(1, icons.value(id));
            }
        if (picker)
            for (int i = 0; i < picker->count(); i++)
                picker->item(i)->setIcon(icons.value(picker->item(i)->data(Qt::UserRole).toUInt()));
        showPreview();
    }

    void iconLoaded() {
        for (unsigned id : requested.values())
            if (loadIcon(id)) requested.remove(id);
        updateIcons();
    }

    void addIcon(unsigned id) {
        if (!picker) return;
        auto* i = new QListWidgetItem(picker);
        i->setData(Qt::UserRole, id);
        i->setToolTip(QString::number((int)id));
        fetchIcon(id);
        i->setIcon(icons.value(id));
    }

    void openPicker() {
        if (openNative()) return;
        if (picker) { picker->window()->raise(); return; }
        auto* d = new QDialog(this);
        d->setAttribute(Qt::WA_DeleteOnClose);
        d->setWindowTitle("Icons");
        d->resize(420, 340);
        auto* v = new QVBoxLayout(d);
        picker = new QListWidget;
        picker->setViewMode(QListView::IconMode);
        picker->setResizeMode(QListView::Adjust);
        picker->setMovement(QListView::Static);
        picker->setIconSize(QSize(32, 32));
        picker->setGridSize(QSize(44, 44));
        v->addWidget(picker);
        connect(picker.data(), &QListWidget::itemDoubleClicked, this, [this, d](QListWidgetItem* i) {
            value->setText(QString::number((int)i->data(Qt::UserRole).toUInt()));
            d->close();
        });
        requested.clear();
        ts3.requestFileList(schid, 0, "", "/icons", rcIcons);
        d->show();
    }

    void reload() {
        if (!*rcIcons) ts3.createReturnCode(pluginID, rcIcons, sizeof(rcIcons));
        pending.clear();
        info->clear();
        title->setText(nick + " in channel \"" + chName + "\"");
        if (names.isEmpty()) ts3.requestPermissionList(schid, nullptr);
        ts3.requestServerGroupList(schid, nullptr);
        ts3.requestChannelGroupList(schid, nullptr);
        ts3.createReturnCode(pluginID, rcList, sizeof(rcList));
        ts3.requestPermissionOverview(schid, dbid, channel, rcList);
    }

    QString label(unsigned id) {
        auto n = names.value(id);
        if (n.first.isEmpty()) return "#" + QString::number(id);
        return mode->currentIndex() == 1 && !n.second.isEmpty() ? n.second : n.first;
    }

    QTreeWidgetItem* node(QTreeWidgetItem* parent, const QString& key, const QString& text, bool bold = false) {
        auto* i = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree);
        i->setText(0, text);
        i->setData(0, Qt::UserRole, key);
        QFont f = tree->font();
        f.setBold(bold);
        i->setFont(0, f);
        return i;
    }

    void perms(QTreeWidgetItem* parent, const Perms& p, bool editable = false) {
        for (auto it = p.begin(); it != p.end(); ++it) {  // QMap: yetki numarası sırası
            QString name = label(it.key());
            if (!name.contains(filter->text(), Qt::CaseInsensitive)) continue;
            Val x = it.value();
            auto* i = new QTreeWidgetItem(parent);
            i->setText(0, name);
            i->setToolTip(0, names.value(it.key()).second);
            i->setData(0, Qt::UserRole + 1, it.key());
            if (x.has) {
                i->setText(1, QString::number(x.value));
                i->setText(2, x.skip ? "✔" : "");
                i->setText(3, x.neg ? "✔" : "");
            }
            if (x.hasGrant) i->setText(4, QString::number(x.grant));
            if (editable && names.value(it.key()).first.startsWith("b_")) {
                Val c = vals.value(1).value(dbid).value(it.key());  // client'taki mevcut değer
                i->setData(0, Qt::UserRole + 2, true);
                i->setCheckState(1, c.has && c.value ? Qt::Checked : Qt::Unchecked);
            }
        }
    }

    Perms allGroups() {
        Perms out;
        for (const Perms& g : vals.value(0))
            for (auto it = g.begin(); it != g.end(); ++it) {
                Val& a = out[it.key()];
                const Val& b = it.value();
                if (b.has && (!a.has || (b.neg && !a.neg) || (b.neg == a.neg && (b.neg ? b.value < a.value : b.value > a.value)))) {
                    a.has = true; a.value = b.value; a.neg = b.neg;
                }
                a.skip |= b.skip;
                if (b.hasGrant && (!a.hasGrant || b.grant > a.grant)) { a.hasGrant = true; a.grant = b.grant; }
            }
        return out;
    }

    Perms effective() {
        Perms out = allGroups();
        for (int type = 1; type <= 4; type++)
            for (const Perms& p : vals.value(type))
                for (auto it = p.begin(); it != p.end(); ++it) {
                    Val& a = out[it.key()];
                    const Val& b = it.value();
                    if (type > 1 && a.skip) continue;
                    if (b.has) { a.has = true; a.value = b.value; a.neg = b.neg; a.skip |= b.skip; }
                    if (b.hasGrant) { a.hasGrant = true; a.grant = b.grant; }
                }
        return out;
    }

    void fill() {
        building = true;
        int scroll = tree->verticalScrollBar()->value();
        auto* cur = tree->currentItem();
        unsigned selId = cur ? cur->data(0, Qt::UserRole + 1).toUInt() : 0;
        QString selKey = selId && cur->parent() ? cur->parent()->data(0, Qt::UserRole).toString() : "";
        tree->setUpdatesEnabled(false);
        tree->clear();

        const char* sections[] = { "Server Groups", "Client", "Channel", "Channel Groups", "Channel Client" };
        const char* keys[] = { "sg", "cl", "ch", "cg", "cc" };
        for (int type = 0; type < 5; type++) {
            auto* s = node(nullptr, keys[type], sections[type]);
            Owners owners = vals.value(type);
            for (auto it = owners.begin(); it != owners.end(); ++it) {
                QString n = type == 0 ? sg.value(it.key(), "Grup " + QString::number(it.key()))
                          : type == 3 ? cg.value(it.key(), "Grup " + QString::number(it.key()))
                          : type == 2 ? chName : nick;
                perms(node(s, keys[type] + QString::number(it.key()), n), it.value(), type == 1);
            }
            if (type == 0 && !owners.isEmpty()) perms(node(s, "sgall", "All", true), allGroups());
        }
        perms(node(nullptr, "all", "All", true), effective());
        Perms every;
        for (unsigned id : names.keys()) if (!(id & 0x8000)) every[id] = Val();
        perms(node(nullptr, "add", "Yetki ekle (tüm yetkiler)"), every, true);

        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            QString key = (*it)->data(0, Qt::UserRole).toString();
            if (!key.isEmpty()) (*it)->setExpanded(open.contains(key) || !filter->text().isEmpty());
            if (selId && (*it)->data(0, Qt::UserRole + 1).toUInt() == selId
                    && (*it)->parent()->data(0, Qt::UserRole).toString() == selKey)
                tree->setCurrentItem(*it);
        }
        tree->setUpdatesEnabled(true);
        tree->doItemsLayout();
        tree->verticalScrollBar()->setValue(scroll);
        building = false;
        updateIcons();
    }

    void change(bool remove) {
        auto* cur = tree->currentItem();
        unsigned id = cur ? cur->data(0, Qt::UserRole + 1).toUInt() : 0;
        if (!id) { info->setText("Önce bir yetki seç."); return; }
        unsigned ids[2];
        int v[2], s[2], n = 0;
        if (remove) {
            Val x = vals.value(1).value(dbid).value(id);
            if (x.has) ids[n++] = id;
            if (x.hasGrant) ids[n++] = id | 0x8000;
        } else {
            bool ok;
            int a = value->text().toInt(&ok);
            if (ok) { ids[n] = id; v[n] = a; s[n] = skip->isChecked(); n++; }
            a = grant->text().toInt(&ok);
            if (ok) { ids[n] = id | 0x8000; v[n] = a; s[n] = 0; n++; }
        }
        if (!n) { info->setText(remove ? "Silinecek client yetkisi yok." : "Geçerli bir sayı gir."); return; }
        ts3.createReturnCode(pluginID, rcEdit, sizeof(rcEdit));
        if (remove) ts3.requestClientDelPerm(schid, dbid, ids, n, rcEdit);
        else ts3.requestClientAddPerm(schid, dbid, ids, v, s, n, rcEdit);
    }

    void exportText() {
        QString path = QFileDialog::getSaveFileName(this, "Export", "permissions.txt", "Text (*.txt)");
        if (path.isEmpty()) return;
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly)) { info->setText("Dosya yazılamadı."); return; }
        QString out = title->text() + "\nPermission\tValue\tSkip\tNegated\tGrant\n";
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            int depth = 0;
            for (auto* p = (*it)->parent(); p; p = p->parent()) depth++;
            out += QString(depth * 2, ' ');
            for (int c = 0; c < 5; c++) out += (*it)->text(c) + (c < 4 ? "\t" : "\n");
        }
        f.write(out.toUtf8());
    }
};

static QPointer<Window> win;

// ---- TS3 plugin arayüzü ----
EXPORT const char* ts3plugin_name() { return "Client Perms Dark"; }
EXPORT const char* ts3plugin_version() { return "2.0"; }
EXPORT int ts3plugin_apiVersion() { return 26; }
EXPORT const char* ts3plugin_author() { return "you"; }
EXPORT const char* ts3plugin_description() { return "Permissions Overview (düzenlenebilir)"; }
EXPORT void ts3plugin_setFunctionPointers(const struct TS3Functions funcs) { ts3 = funcs; }
EXPORT int ts3plugin_init() { ctx = new QObject; ctx->moveToThread(qApp->thread()); return 0; }
EXPORT void ts3plugin_shutdown() {
    delete win.data();
    delete ctx;
    ctx = nullptr;
    free(pluginID);
    pluginID = nullptr;
}
EXPORT void ts3plugin_registerPluginID(const char* id) { pluginID = _strdup(id); }
EXPORT void ts3plugin_freeMemory(void* data) { free(data); }

EXPORT void ts3plugin_initMenus(struct PluginMenuItem*** menuItems, char** menuIcon) {
    *menuItems = (PluginMenuItem**)calloc(2, sizeof(PluginMenuItem*));
    PluginMenuItem* item = (PluginMenuItem*)calloc(1, sizeof(PluginMenuItem));
    item->type = PLUGIN_MENU_TYPE_CLIENT;
    item->id = 1;
    strcpy_s(item->text, PLUGIN_MENU_BUFSZ, "Permissions Overview (Edit)");
    (*menuItems)[0] = item;
    *menuIcon = (char*)calloc(PLUGIN_MENU_BUFSZ, 1);
}

EXPORT void ts3plugin_onMenuItemEvent(uint64 schid, enum PluginMenuType type, int menuItemID, uint64 selected) {
    if (type != PLUGIN_MENU_TYPE_CLIENT || menuItemID != 1) return;
    anyID client = (anyID)selected;
    uint64 dbid = 0, channel = 0;
    if (ts3.getClientVariableAsUInt64(schid, client, CLIENT_DATABASE_ID, &dbid) != ERROR_ok || !dbid) return;
    char* s = nullptr;
    QString nick, chName;
    if (ts3.getClientVariableAsString(schid, client, CLIENT_NICKNAME, &s) == ERROR_ok) { nick = str(s); ts3.freeMemory(s); }
    if (ts3.getChannelOfClient(schid, client, &channel) == ERROR_ok &&
        ts3.getChannelVariableAsString(schid, channel, CHANNEL_NAME, &s) == ERROR_ok) { chName = str(s); ts3.freeMemory(s); }
    ui([=] {
        if (!win) { win = new Window; win->setAttribute(Qt::WA_DeleteOnClose); }
        if (win->schid != schid) { win->names.clear(); win->sg.clear(); win->cg.clear(); }
        win->schid = schid; win->dbid = dbid; win->channel = channel;
        win->nick = nick; win->chName = chName;
        win->vals.clear();
        win->reload();
        win->fill();
        win->show(); win->raise(); win->activateWindow();
    });
}

EXPORT void ts3plugin_onPermissionListEvent(uint64, unsigned int id, const char* name, const char* desc) {
    QString n = str(name), d = str(desc);
    if (!n.isEmpty()) ui([=] { if (win) win->names[id] = qMakePair(n, d); });
}
static void refill() { ui([] { if (win) win->timer.start(50); }); }
EXPORT void ts3plugin_onPermissionListFinishedEvent(uint64) { refill(); }
EXPORT void ts3plugin_onServerGroupListEvent(uint64, uint64 id, const char* name, int, int, int) {
    QString n = str(name);
    ui([=] { if (win) win->sg[id] = n; });
}
EXPORT void ts3plugin_onServerGroupListFinishedEvent(uint64) { refill(); }
EXPORT void ts3plugin_onChannelGroupListEvent(uint64, uint64 id, const char* name, int, int, int) {
    QString n = str(name);
    ui([=] { if (win) win->cg[id] = n; });
}
EXPORT void ts3plugin_onChannelGroupListFinishedEvent(uint64) { refill(); }
EXPORT void ts3plugin_onPermissionOverviewEvent(uint64 schid, uint64 dbid, uint64, int type, uint64 id1, uint64 id2,
        unsigned int id, int value, int neg, int skip) {
    ui([=] {
        if (!win || win->schid != schid || win->dbid != dbid) return;
        Val& v = win->pending[type][type == 3 ? id2 : id1][id & 0x7FFF];
        if (id & 0x8000) { v.hasGrant = true; v.grant = value; }
        else { v.has = true; v.value = value; v.neg = neg; v.skip = skip; }
    });
}
EXPORT void ts3plugin_onPermissionOverviewFinishedEvent(uint64) {
    ui([] {
        if (!win) return;
        win->vals = win->pending;
        win->pending.clear();
        win->timer.start(50);
    });
}

EXPORT void ts3plugin_onFileListEvent(uint64 schid, uint64 channelID, const char*, const char* name,
        uint64, uint64, int, uint64, const char*) {
    QString n = str(name);
    if (channelID != 0 || !n.startsWith("icon_")) return;
    unsigned id = n.mid(5).toUInt();
    ui([=] { if (win && win->schid == schid) win->addIcon(id); });
}
EXPORT void ts3plugin_onFileTransferStatusEvent(anyID, unsigned int, const char*, uint64, uint64) {
    ui([] { if (win) win->iconLoaded(); });
}

static int result(const char* msg, unsigned error, const char* rc) {
    if (!rc || !*rc) return 0;
    if (strcmp(rc, rcIcons) == 0) {
        QString m = str(msg);
        if (error != ERROR_ok && error != 0x0501) ui([=] { if (win) win->info->setText("Icon hatası: " + m); });
        return 1;
    }
    bool list = strcmp(rc, rcList) == 0;
    if (!list && strcmp(rc, rcEdit) != 0) return 0;
    QString m = str(msg);
    ui([=] {
        if (!win) return;
        if (error == ERROR_ok) { if (!list) win->reload(); }
        else if (!(list && error == 0x0501)) {
            if (!list) win->fill();  // reddedildiyse tik eski haline döner
            win->info->setText("Hata: " + m);
        }
    });
    return 1;
}
EXPORT int ts3plugin_onServerErrorEvent(uint64, const char* msg, unsigned int error, const char* rc, const char*) {
    return result(msg, error, rc);
}
EXPORT int ts3plugin_onServerPermissionErrorEvent(uint64, const char* msg, unsigned int error, const char* rc, unsigned int) {
    return result(msg, error, rc);
}
