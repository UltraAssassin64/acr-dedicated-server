// Our pages in the game's Data Hub (F2): "LEVELS AND CREDITS" under Templar Profile, "SERVER SETTINGS" under Options
// with "BOTS" and the game's rules in it, and "BOT OPTIONS" for one bot, which only opens from a list of players (pause
// menu, lobby). They borrow the graphics options' layout, keep some of its rows (the last one is CONFIRM) and hide the
// rest; settings that find no row are scrolled to. The other pages are the first one with other settings (Setup).
// tools/menu_compile.py turns this, with the list of rules in src/services/rules.txt, into client/injector/menu_page.inc,
// which the client adds to the game's menu while it loads.

var W = Common.Framework.Widgets;
var Tree = Common.Framework.Pages.PagesTree;

// Which rules a page shows, by the page's name in the tree.
_global.acrPages = new Object();

// New entries at the bottom of the game's menus.
Tree.PagesTree.prototype.acrLoadTree = Tree.PagesTree.prototype.LoadTree;
Tree.PagesTree.prototype.LoadTree = function(xml) {
  this.acrLoadTree(xml);
  this.acrAddPage("TemplarProfile", "AcrLevels", "LEVELS AND CREDITS", "feAcrLevels");
  if (this.GetPageNode("GameOptions") == undefined) { return; }  // another tree
  this.acrAddPage("Root", "AcrBot", "BOT OPTIONS", "feAcrBot");
  this.GetPageNode("AcrBot").__set__State("HIDDEN");
  this.acrAddMenu("GameOptions", "AcrServer", "SERVER SETTINGS");
  this.acrAddPage("AcrServer", "AcrBots", "BOTS", "feAcrBots");
  this.acrAddRules("AcrServer", "AcrMatchmaking", "MATCHMAKING", "matchmaking");
  this.acrAddRules("AcrServer", "AcrMatch", "MATCH", "match");
  this.acrAddMenu("AcrServer", "AcrGlobal", "GLOBAL");
  this.acrAddRules("AcrGlobal", "AcrKills", "KILLS AND STUNS", "global.kills");
  this.acrAddRules("AcrGlobal", "AcrTargeting", "TARGETING AND CHASES", "global.targeting");
  this.acrAddRules("AcrGlobal", "AcrMeter", "THREAT METER", "global.meter");
  this.acrAddMenu("AcrServer", "AcrModes", "GAME MODES");
  var modes = _global.acrRows("mode names");
  var i = 0;
  while (i < modes.length) {
    var name = "AcrMode" + i;
    var prefix = "mode." + modes[i][0] + ".";
    this.acrAddMenu("AcrModes", name, modes[i][1]);
    this.acrAddRules(name, name + "Time", "LENGTH AND PLAYERS", "mode.time", prefix);
    this.acrAddRules(name, name + "Targets", "TARGETS", "mode.targets", prefix);
    this.acrAddRules(name, name + "Spawns", "SPAWNS", "mode.spawns", prefix);
    this.acrAddRules(name, name + "Goals", "GOALS AND SCORE", "mode.goals", prefix);
    i = i + 1;
  }
  // What counts for all abilities, and at the bottom the way to each one: picked as for an ability set.
  this.acrAddRules("AcrServer", "AcrAbilities", "ABILITIES", "abilities");
  var picks = ["EACH ABILITY", "EACH PERK", "EACH KILL STREAK", "EACH LOSS STREAK"];
  var links = [];
  i = 0;
  while (i < picks.length) {
    this.acrAddPage("AcrAbilities", "AcrPick" + i, picks[i], "feAcrPick");
    this.GetPageNode("AcrPick" + i).__set__Asset("feCustomizeAbilitySet_AbilitySelection");
    _global.acrPages["AcrPick" + i] = i;
    this.acrAddRules("AcrPick" + i, "AcrAbility" + i, "ABILITY", "ability");
    links.push(["AcrPick" + i, picks[i] + "..."]);
    i = i + 1;
  }
  _global.acrPages["AcrAbilities"].links = links;
  this.acrAddMenu("AcrServer", "AcrScoring", "SCORING");
  this.acrAddRules("AcrScoring", "AcrBonuses", "ALL BONUSES", "scoring");
  var kinds = ["KILL BONUSES", "ACTION BONUSES", "TEAM BONUSES", "MATCH BONUSES"];  // Bonuses.BONUS_TYPE_KILL...
  i = 0;
  while (i < kinds.length) {
    this.acrAddRules("AcrScoring", "AcrBonuses" + i, kinds[i], "", "");
    _global.acrPages["AcrBonuses" + i].bonuses = i;
    i = i + 1;
  }
  this.acrAddMenu("AcrServer", "AcrProgression", "PROGRESSION");
  this.acrAddRules("AcrProgression", "AcrRewards", "XP AND CREDITS", "progression.rewards");
  this.acrAddRules("AcrProgression", "AcrXp", "XP FOR EACH LEVEL", "progression.levels");
  this.acrAddRules("AcrProgression", "AcrUnlocks", "UNLOCKS AND CHALLENGES", "progression.unlocks");
  this.acrAddRules("AcrServer", "AcrShop", "SHOP", "shop");
  this.acrAddPage("AcrServer", "AcrReset", "ALL RULES BACK TO STANDARD", "feAcrReset");
};
Tree.PagesTree.prototype.acrAddPage = function(under, name, title, type) {
  var menu = this.GetPageNode(under);
  if (menu == undefined || this.GetPageNode(name) != undefined) { return; }
  var node = new Tree.PageNode("PageNode");
  node.__set__PageName(name);
  node.__set__ClassName("Menu.GamePages." + type);
  node.__set__Asset("feGraphicsOptions");
  node.__set__State("ENABLED");
  node.__set__LocalizedName(title);
  menu.AddChild(node);
  this.m_Tree[name] = node;
};
Tree.PagesTree.prototype.acrAddMenu = function(under, name, title) {
  this.acrAddPage(under, name, title, "");
  this.GetPageNode(name).__set__ClassName("Menu.Others.TreeNav");
  this.GetPageNode(name).__set__Asset("TreeNav");
};
Tree.PagesTree.prototype.acrAddRules = function(under, name, title, rows, prefix) {
  this.acrAddPage(under, name, title, "feAcrRules");
  var page = new Object();
  page.title = title;
  page.rows = rows;
  page.prefix = prefix;
  _global.acrPages[name] = page;
};
// A list that tools/menu_compile.py made from the rules: rows of fields.
_global.acrRows = function(name) {
  var rows = _global.acrText[name].split("~");
  var i = 0;
  while (i < rows.length) {
    rows[i] = rows[i].split("|");
    i = i + 1;
  }
  return rows;
};

// The popup that renames an ability set also takes our custom values. Ours opens with the cursor in the field.
var R = Popups.PopupRenameAbSlot.prototype;
R.acrOnInit = R.OnInit;
R.OnInit = function(params) {
  this.acrOnInit(params);
  if (params.SlotSelectionPage.m_AcrLevels) {
    this.m_RenameSlotInputBox.SetMaxLength(11);
    this.SetFocus(this.m_RenameSlotInputBox);
  }
};

_global.Menu.GamePages.feAcrLevels = function(container, asset, params) {
  super(container, asset, params, true, true);
};
extends(Menu.GamePages.feAcrLevels, Common.Framework.Pages.Page);
var P = Menu.GamePages.feAcrLevels.prototype;

// The settings: title, the client's name for the value, what the list offers, and for lists of words the word for
// each (then without "CUSTOM...").
P.Setup = function() {
  this.m_Vars = this.MakeVars("ACR_PROFILE_", ["LEVEL", "PRESTIGE", "CREDITS"]);
  this.m_Labels = [];
  this.m_Titles = ["LEVEL", "PRESTIGE", "CREDITS"];
  this.m_Presets = [[1, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50], [0, 1, 2, 3, 4, 5, 10, 25, 50, 75, 99],
                    [0, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000, 1000000]];
  this.m_Min = [1, 0, 0];
  this.m_Max = [50, 99, 999999999];
  this.m_Step = [1, 1, 500];
};

P.MakeVars = function(prefix, names) {
  this.m_ReadyVar = new Common.Data.SimpleDataVar(prefix + "READY", 1, 0);
  this.m_ApplyVar = new Common.Data.SimpleDataVar(prefix + "APPLY", 1, 0);
  var vars = [];
  var i = 0;
  while (i < names.length) {
    vars.push(new Common.Data.SimpleDataVar(prefix + names[i], 1, 0));
    i = i + 1;
  }
  return vars;
};

P.OnInit = function(params) {
  var E = Common.Utils.Event;
  this.m_Tree = params.pageTree;
  this.m_PopupOpened = false;
  this.m_AcrLevels = true;
  this.m_Custom = -1;
  this.m_CustomText = "CUSTOM...";
  this.m_Node = params.nodeName;
  this.m_List = this.m_View.cp_OptionList;
  this.m_AllRows = [];  // the layout has at least five rows we can use, nine in the community's edit of the game's menu file
  this.m_AllAt = [];    // their places in the list
  var i = 0;
  while (i < this.m_List.GetListLength()) {
    var row = this.m_List.GetItem(i);
    if (row instanceof W.MultiChoiceButton) {
      this.m_AllRows.push(row);
      this.m_AllAt.push(i);
    } else {
      this.HideRow(row);
    }
    i = i + 1;
  }
  // CONFIRM: a row without its box for a value, which goes back instead of opening its list.
  this.m_Confirm = this.m_AllRows.pop();
  this.m_AllAt.pop();
  this.m_Confirm.__set__text("CONFIRM");
  this.m_Confirm.m_ChoiceArray = [""];
  this.m_Confirm.m_CurrentIndex = 0;
  this.m_Confirm.m_Label.__set__text("");
  this.m_Confirm.m_Label._visible = false;
  this.m_Confirm.m_Page = this;
  this.m_Confirm.DisplayList = function() {
    this.DispatchEvent(Common.Utils.Event.KEY_UNLOCK_INPUTS);
    this.m_Page.goBackPage();
  };
  i = 0;
  while (i < this.m_AllRows.length) {
    var one = this.m_AllRows[i];
    one.m_Page = this;
    one.acrDisplayList = one.DisplayList;
    one.AddEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
    // The lists of the lower rows open higher up, or they would leave the screen.
    if (i > 3) { one.m_OptionList._y = one.m_OptionList._y - (i - 3) * 36; }
    i = i + 1;
  }
  this.m_Scroll = this.m_View.cp_ScrollHolder.cp_Scroll;  // the community's edit also has a scroll bar
  this.Setup();
  this.Arrange();
  this.m_List.SelectFirstFocusable();
  this.m_List.AddEventListener(E.CANCEL, this.goBackPage, this);
  this.m_List.AddEventListener(E.KEY_PRESS, this.OnKey, this);
  this.ReadValues();
  this.m_Alive = true;
  this.Tick();
};

P.HideRow = function(row) {
  row.__set__focusable(false);
  row.Hide();
  row._y = -10000;
};
// Gives the settings their rows, with CONFIRM right below.
P.Arrange = function() {
  this.m_Rows = [];     // the rows that show settings...
  this.m_RowAt = [];    // ...and their places in the list
  this.m_Choices = [];  // per row: the value behind each choice
  this.m_Values = [];   // per setting
  this.m_Edited = [];
  this.m_Seen = [];
  this.m_Shift = 0;     // the setting in the first row
  var i = 0;
  while (i < this.m_AllRows.length) {
    var row = this.m_AllRows[i];
    if (i < this.m_Titles.length) {
      row.__set__focusable(true);
      row.Show();
      row._y = i * 36;
      this.m_Rows.push(row);
      this.m_RowAt.push(this.m_AllAt[i]);
    } else {
      this.HideRow(row);
    }
    i = i + 1;
  }
  this.m_Confirm._y = this.m_Rows.length * 36;
  this.m_Hidden = this.m_Titles.length - this.m_Rows.length;  // how far the settings scroll
  this.m_View.cp_ScrollHolder._visible = this.m_Hidden > 0;
  this.m_Confirm.__set__text("CONFIRM");
};

// While the page is open it follows what the server has, until the player changes something.
P.Tick = function() {
  if (!this.m_Alive) { return; }
  if (this.m_Scroll != undefined && this.m_Hidden > 0 && this.m_Scroll.OnScrollChanged != this.m_OnScroll) {
    this.m_OnScroll = mx.utils.Delegate.create(this, this.ScrollTo);
    this.m_Scroll.OnScrollChanged = this.m_OnScroll;
  }
  this.ShowScroll();
  if (this.__get__isFullyDisplayed() && Menu.MenuController.__get__Instance().IsVisible() && !this.IsBusy()) { this.Follow(); }
  setTimeout(mx.utils.Delegate.create(this, this.Tick), 500);
};
P.IsBusy = function() {
  if (this.m_Changed || this.m_PopupOpened) { return true; }
  var r = 0;
  while (r < this.m_Rows.length) {
    if (this.m_Rows[r].m_IsDropDownOpen) { return true; }
    r = r + 1;
  }
  return false;
};
P.Follow = function() {
  var ready = this.m_ReadyVar.RefreshAndGetVar() == 1;
  if (ready != this.m_Ready) {
    this.ReadValues();
    return;
  }
  var i = 0;
  while (i < this.m_Values.length) {
    var v = this.m_Vars[i].RefreshAndGetVar();
    if (v != this.m_Seen[i]) {
      this.m_Seen[i] = v;
      this.SetValue(i, v);
    }
    i = i + 1;
  }
};

// What the server has now. Also when the page opens for real: it is created for its preview.
P.ReadValues = function() {
  this.m_Ready = this.m_ReadyVar.RefreshAndGetVar() == 1;
  this.m_Changed = false;
  this.m_Seen = [];
  var i = 0;
  while (i < this.m_Titles.length) {
    this.m_Seen[i] = this.m_Vars[i].RefreshAndGetVar();
    this.m_Edited[i] = false;
    this.SetValue(i, this.m_Seen[i]);
    i = i + 1;
  }
};

P.OnDisplayFull = function() {
  if (!this.IsBusy()) { this.ReadValues(); }
};

P.SetValue = function(i, v) {
  if (this.m_Ready && v >= 0) {  // -1: nothing to set now
    if (v > this.m_Max[i]) { v = this.m_Max[i]; }
    if (v < this.m_Min[i]) { v = this.m_Min[i]; }
  }
  this.m_Values[i] = v;
  var r = i - this.m_Shift;
  if (r >= 0 && r < this.m_Rows.length) { this.Draw(r); }
};

// Shows a setting in a row and offers its value among the presets, so that the list opens on it.
P.Draw = function(r) {
  var i = this.m_Shift + r;
  var v = this.m_Values[i];
  var row = this.m_Rows[r];
  var presets = this.m_Presets[i];
  var choices = [];
  var values = [];
  var at = -1;
  var k = 0;
  while (k < presets.length) {
    if (at < 0 && v <= presets[k]) {
      at = choices.length;
      if (v < presets[k]) {
        choices.push(this.Label(i, v));
        values.push(v);
      }
    }
    choices.push(this.Label(i, presets[k]));
    values.push(presets[k]);
    k = k + 1;
  }
  if (at < 0) {
    at = choices.length;
    choices.push(this.Label(i, v));
    values.push(v);
  }
  if (this.HasCustom(i)) { choices.push(this.m_CustomText); }
  if (!this.m_Ready || !(v >= 0)) {
    choices = ["-"];
    values = [v];
    at = 0;
  }
  this.m_Choices[r] = values;
  row.__set__text(this.m_Titles[i]);
  row.m_OptionList.RemoveAllWidgets();
  row.m_OptionList.m_Index = -1;
  row.m_OptionList.m_FocusedWidget = undefined;
  row.m_ChoiceArray = choices;
  row.m_CurrentIndex = at;
  row.m_Label.__set__text(choices[at]);
};

P.HasCustom = function(i) { return this.m_Labels[i] == undefined; };

// Shows the settings from this one on.
P.ScrollTo = function(shift) {
  if (shift > this.m_Hidden) { shift = this.m_Hidden; }
  if (shift < 0) { shift = 0; }
  if (shift == this.m_Shift) { return; }
  this.m_Shift = shift;
  var r = 0;
  while (r < this.m_Rows.length) {
    this.Draw(r);
    r = r + 1;
  }
  this.ShowScroll();
};
P.ShowScroll = function() {
  if (this.m_Hidden < 1) { return; }
  if (this.m_Scroll == undefined) {
    this.m_Confirm.__set__text("CONFIRM  (" + (this.m_Shift + 1) + " TO " + (this.m_Shift + this.m_Rows.length) + " OF " +
                               this.m_Titles.length + ")");
    return;
  }
  this.m_Scroll.scrollSteps = this.m_Hidden;
  this.m_Scroll._visible = true;
  this.m_Scroll.Scroll._visible = true;
  this.m_Scroll.BackLine._visible = true;
  if (!this.m_Scroll.scrolling) { this.m_Scroll.scrollValue = this.m_Shift; }
};

P.Label = function(i, v) {
  var labels = this.m_Labels[i];
  if (labels == undefined) { return "" + v; }
  var k = 0;
  while (k < labels.length) {
    if (this.m_Presets[i][k] == v) { return labels[k]; }
    k = k + 1;
  }
  if (v == 0) { return "NONE"; }  // a bot without an ability set
  return "CUSTOM";
};

P.Change = function(i, v) {
  if (!this.m_Ready || v == this.m_Values[i]) { return; }
  this.m_Changed = true;
  this.m_Edited[i] = true;
  this.m_Values[i] = v;
  this.Changed(i, v);
};
// The game keeps one XP total: below level 50 there is no prestige, and with prestige the level is 50.
P.Changed = function(i, v) {
  if (i == 0 && v < 50 && this.m_Values[1] > 0) { this.SetValue(1, 0); }
  if (i == 1 && v > 0 && this.m_Values[0] < 50) { this.SetValue(0, 50); }
};

// The row the player is on; -1 = CONFIRM.
P.RowOf = function(index) {
  var r = 0;
  while (r < this.m_RowAt.length) {
    if (this.m_RowAt[r] == index) { return r; }
    r = r + 1;
  }
  return -1;
};

P.OnChosen = function() {
  var r = this.RowOf(this.m_List.GetIndex());
  if (r < 0) { return; }
  var at = this.m_Rows[r].m_CurrentIndex;
  if (this.m_Rows[r].m_ChoiceArray[at] == this.m_CustomText) { this.AskCustom(this.m_Shift + r); } else { this.Change(this.m_Shift + r, this.m_Choices[r][at]); }
};

// "CUSTOM...": type the value. The popup calls RenameAbilitySet on OK, then RefreshListIndex, also on Cancel.
P.AskCustom = function(i) {
  if (!this.m_Ready || this.m_PopupOpened) { return; }
  this.m_PopupOpened = true;
  this.m_Custom = i;
  var L = Common.Localization.LocalizationManagerBase;
  var C = Popups.PopupController;
  var extra = new Object();
  extra.SlotSelectionPage = this;
  C.__get__Instance().AddPopupOfType(C.POPUP_RENAME_ABILITY_SLOT, "ACR_LEVELS_CUSTOM",
      this.m_Titles[i] + " (" + this.Number(i, this.m_Min[i]) + " TO " + this.Number(i, this.m_Max[i]) + ")",
      this.Number(i, this.m_Values[i]),
      L.OK.text, L.CANCEL.text, null, null, null, null, null, null, null, extra);
};

P.Number = function(i, v) { return "" + v; };  // as it is typed

P.RenameAbilitySet = function(text) {
  var i = this.m_Custom;
  var v = this.ReadNumber(text);
  if (i < 0 || v < 0) { return; }
  if (v > this.m_Max[i]) { v = this.m_Max[i]; }
  if (v < this.m_Min[i]) { v = this.m_Min[i]; }
  this.Change(i, v);
};

P.RefreshListIndex = function() {
  var i = this.m_Custom;
  this.m_Custom = -1;
  this.m_PopupOpened = false;
  if (i >= 0) { this.SetValue(i, this.m_Values[i]); }
};

// Digits, with commas, dots or spaces between them ("25,000"); -1 for anything else.
P.ReadNumber = function(text) {
  var v = -1;
  var i = 0;
  while (i < text.length) {
    var c = text.charCodeAt(i);
    if (c >= 48 && c <= 57) {
      if (v < 0) { v = 0; }
      v = v * 10 + c - 48;
    } else if (c != 44 && c != 46 && c != 32) { return -1; }
    i = i + 1;
  }
  return v;
};

// The list hears of each key first and then moves its selection by one row.
P.OnKey = function(type, key) {
  var S = Common.Framework.BaseTypes.PadState;
  var r = this.RowOf(this.m_List.GetIndex());
  if (r < 0 || this.m_PopupOpened || this.m_Rows[r].m_IsDropDownOpen) { return; }
  // At the edge the settings move instead: from a row further in, the list comes back to this one.
  if (key == S.DOWN && r == this.m_Rows.length - 1 && this.m_Shift < this.m_Hidden) {
    this.ScrollTo(this.m_Shift + 1);
    this.m_List.SetIndex(this.m_RowAt[r - 1]);
  }
  if (key == S.UP && r == 0 && this.m_Shift > 0) {
    this.ScrollTo(this.m_Shift - 1);
    this.m_List.SetIndex(this.m_RowAt[1]);
  }
  var d = 0;
  if (key == S.LEFT) { d = -1; }
  if (key == S.RIGHT) { d = 1; }
  if (d == 0 || !this.m_Ready) { return; }
  var i = this.m_Shift + r;
  var v = this.m_Values[i];
  if (!(v >= 0)) { return; }
  v = v + d * this.m_Step[i];
  if (this.m_Labels[i] != undefined || this.m_ByList) {  // the next one in the list
    var at = 0;
    while (this.m_Choices[r][at] != this.m_Values[i]) { at = at + 1; }
    v = this.m_Choices[r][at + d];
    if (v == undefined) { return; }
  }
  if (v > this.m_Max[i]) { v = this.m_Max[i]; }
  if (v < this.m_Min[i]) { v = this.m_Min[i]; }
  this.Change(i, v);
  this.SetValue(i, v);
};

P.goBackPage = function() {
  if (this.m_PopupOpened) { return; }
  if (!this.m_Changed) {
    this.Leave();
    return;
  }
  this.Ask();
};
P.Ask = function() {
  this.m_PopupOpened = true;
  var L = Common.Localization.LocalizationManagerBase;
  Popups.PopupController.__get__Instance().AddPopup("ACR_LEVELS", "LEVELS AND CREDITS",
      "Change your profile to level " + this.m_Values[0] + ", prestige " + this.m_Values[1] + " and " +
      this.m_Values[2] + " credits?", L.OK.text, L.CANCEL.text, this, this.OnConfirm, this.OnRefuse);
};

P.OnConfirm = function() {
  var i = 0;
  while (i < this.m_Values.length) {
    this.m_Vars[i].SetVar(this.m_Values[i], 1);
    i = i + 1;
  }
  this.m_ApplyVar.SetVar(1, 1);
  this.OnRefuse();
};

P.OnRefuse = function() {
  this.m_PopupOpened = false;
  this.m_Changed = false;
  this.Leave();
};
P.Leave = function() { this.m_Tree.PopPage(); };

P.OnDestroy = function() {
  this.m_Alive = false;
  var E = Common.Utils.Event;
  this.m_List.RemoveEventListener(E.CANCEL, this.goBackPage, this);
  this.m_List.RemoveEventListener(E.KEY_PRESS, this.OnKey, this);
  var r = 0;
  while (r < this.m_AllRows.length) {
    this.m_AllRows[r].RemoveEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
    r = r + 1;
  }
};

P.MouseDownHandler = function() {
  if (this.m_Hidden > 0) { this.m_Scroll.MouseDownHandler(); }
  if (!this.m_Scroll.scrolling) { this.m_List.MouseDownHandler(); }
};
P.MouseMoveHandler = function() {
  if (this.m_Hidden > 0) { this.m_Scroll.MouseMoveHandler(); }
  if (!this.m_Scroll.scrolling) { this.m_List.MouseMoveHandler(); }
};
P.MouseUpHandler = function() {
  if (this.m_Hidden > 0) { this.m_Scroll.MouseUpHandler(); }
  this.m_List.MouseUpHandler();
};
P.MouseWheelHandler = function(delta) {
  var r = 0;
  while (r < this.m_Rows.length) {
    if (this.m_Rows[r].m_IsDropDownOpen) {
      this.m_List.MouseWheelHandler(delta);
      return;
    }
    r = r + 1;
  }
  if (delta < 0) { this.ScrollTo(this.m_Shift + 1); }
  if (delta > 0) { this.ScrollTo(this.m_Shift - 1); }
};

// BOTS: what the server window's bot commands set. No question at the end: all of it can be changed back.
_global.Menu.GamePages.feAcrBots = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrBots, Menu.GamePages.feAcrLevels);
P = Menu.GamePages.feAcrBots.prototype;

P.Setup = function() {
  this.m_Vars = this.MakeVars("ACR_MATCH_", ["BOTS", "DIFFICULTY", "ATTACK", "NEAR", "BRING", "SET", "NOTICE", "STEALTH", "REACTION",
                                             "ABILITIES", "BREAKERS", "CLIMBS", "HIDE", "CHECK"]);
  this.Clear();
  this.Words("BOTS IN THE MATCH", ["0", "1", "2", "3", "4", "5", "6", "7"]);
  this.AddDifficulty();
  this.Words("BOTS ATTACK", ["OFF", "ON"]);
  this.Add("BOTS STAY NEAR YOU", [0, 20, 40, 80, 150], ["OFF", "20 M", "40 M", "80 M", "150 M"], 500);
  this.Words("TELEPORT BOTS NEAR YOU", ["NO", "YES"]);
  this.AddSet(true);
  this.AddDials();
};

P.Clear = function() {
  this.m_Titles = [];
  this.m_Presets = [];
  this.m_Labels = [];
  this.m_Min = [];
  this.m_Max = [];
  this.m_Step = [];
};
P.Add = function(title, presets, labels, most) {
  this.m_Titles.push(title);
  this.m_Presets.push(presets);
  this.m_Labels.push(labels);
  this.m_Min.push(0);
  this.m_Max.push(most);
  this.m_Step.push(5);
};
// Words for 0, 1, 2...
P.Words = function(title, labels) {
  var values = [];
  while (values.length < labels.length) { values.push(values.length); }
  this.Add(title, values, labels, labels.length - 1);
};
P.AddDifficulty = function() {
  this.m_Difficulty = this.m_Titles.length;
  this.Words("DIFFICULTY", ["EASY", "NORMAL", "HARD"]);
  this.m_Max[this.m_Difficulty] = 3;  // dials of its own
};
// kLoadouts in src/bots/abilities.cpp, from 1.
P.AddSet = function(random) {
  var words = ["BEGINNER", "TRAPPER", "GATEKEEPER", "BLENDER", "STALKER", "RUNNER", "CHASER", "POISONER", "ESCAPE ARTIST",
               "DISRUPTOR", "GHOST", "MARKSMAN", "SILENCER"];
  var labels = [];
  var values = [];
  if (random) {
    labels.push("RANDOM");
    values.push(0);
  }
  var k = 0;
  while (k < words.length) {
    labels.push(words[k]);
    k = k + 1;
    values.push(k);
  }
  this.Add("ABILITY SET", values, labels, words.length);
};
// page_dials in src/bots/skill.cpp, and what easy, normal and hard make of each.
P.AddDials = function() {
  this.m_Dials = this.m_Titles.length;
  this.m_DialSets = [[25, 15, 20, 20, 15, 15, 5, 15], [50, 50, 50, 50, 50, 50, 30, 50], [80, 80, 85, 90, 90, 90, 60, 85]];
  var titles = ["NOTICE PURSUERS", "STEALTH", "REACTION SPEED", "USE OF ABILITIES", "USE OF CHASE BREAKERS", "CLIMBING", "HIDING",
                "SEARCH HIDING SPOTS"];
  var k = 0;
  while (k < titles.length) {
    this.Add(titles[k], [0, 20, 40, 50, 60, 80, 100], undefined, 100);
    k = k + 1;
  }
};

// The difficulty is the name of a set of dials.
P.Changed = function(i, v) {
  var sets = this.m_DialSets;
  var k = 0;
  if (i == this.m_Difficulty && v < 3) {
    while (k < sets[v].length) {
      this.m_Edited[this.m_Dials + k] = true;
      this.SetValue(this.m_Dials + k, sets[v][k]);
      k = k + 1;
    }
  }
  if (i >= this.m_Dials && i < this.m_Dials + sets[0].length) {
    var level = 3;
    var s = 0;
    while (s < 3) {
      var same = true;
      k = 0;
      while (k < sets[s].length) {
        if (sets[s][k] != this.m_Values[this.m_Dials + k]) { same = false; }
        k = k + 1;
      }
      if (same) { level = s; }
      s = s + 1;
    }
    this.m_Edited[this.m_Difficulty] = level < 3;
    this.SetValue(this.m_Difficulty, level);
  }
};
P.Ask = function() { this.OnConfirm(); };
// Only what was changed here: something else may have changed on the server meanwhile.
P.OnConfirm = function() {
  var i = 0;
  while (i < this.m_Values.length) {
    if (this.m_Edited[i]) { this.m_Vars[i].SetVar(this.m_Values[i], 1); }
    i = i + 1;
  }
  this.m_ApplyVar.SetVar(1, 1);
  this.OnRefuse();
};

// The game's rules, a page for each part of src/services/rules.txt. The server puts them into the game settings it sends,
// and every player's client puts them into the running game (client/injector/rules.cpp).
_global.Menu.GamePages.feAcrRules = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrRules, Menu.GamePages.feAcrBots);
P = Menu.GamePages.feAcrRules.prototype;

P.Setup = function() {
  this.MakeVars("ACR_MATCH_", []);
  this.m_SlotVar = new Common.Data.SimpleDataVar("ACR_RULE_SLOT", 1, 0);
  this.m_ValueVar = new Common.Data.SimpleDataVar("ACR_RULE_VALUE", 1, 0);
  this.m_StandardVar = new Common.Data.SimpleDataVar("ACR_RULE_STANDARD", 1, 0);
  this.m_ApplyVar = new Common.Data.SimpleDataVar("ACR_RULE_APPLY", 1, 0);
  this.m_ByList = true;
  this.Clear();
  this.m_Slots = [];     // per setting: the client's number for the rule, -1 for the rows that are none...
  this.m_Units = [];     // ...its unit: s seconds, m metres, t time, M minutes, x and % percent, b yes or no, o 0 = standard...
  this.m_Digits = [];    // ...its decimals...
  this.m_Standard = [];  // ...what the game itself has...
  this.m_Back = [];      // ...whether it goes back to that...
  this.m_Go = [];        // ...and for a row that leads to another page, that page
  var page = _global.acrPages[this.m_Node];
  this.m_Name = page.title;
  var prefix = page.prefix;
  if (page.rows == "ability") { prefix = "ability." + _global.acrAbility + "."; }
  if (prefix == undefined) { prefix = ""; }
  var i = 0;
  if (page.bonuses != undefined) {
    var U = Common.Data.Unlockables.Unlockable;
    var all = Common.Data.ServiceManager.__get__Instance().unlockableService.GetUnlockables(U.TYPE_BONUSES);
    while (i < all.length) {
      if (all[i].Get_bonusType() == page.bonuses) {
        this.AddRule("bonus." + all[i].Get_ID(), "p", 0, 0, 30000, all[i].Get_name().toUpperCase());
      }
      i = i + 1;
    }
  } else {
    var rows = _global.acrRows(page.rows);
    while (i < rows.length) {
      var f = rows[i];
      this.AddRule(prefix + f[0], f[1], f[2] * 1, f[3] * 1, f[4] * 1, f[5]);
      i = i + 1;
    }
  }
  if (page.rows == "progression.levels") {
    var level = _global.acrRows("level")[0];
    i = 2;
    while (i <= 50) {
      this.AddRule("level." + i, level[1], 0, level[3] * 1, level[4] * 1, level[5] + " " + i);
      i = i + 1;
    }
  }
  this.m_Found = this.m_Slots.length > 0;
  i = 0;
  while (page.links != undefined && i < page.links.length) {
    this.AddOther(page.links[i][1], page.links[i][0]);
    i = i + 1;
  }
  this.m_BackRow = -1;
  if (this.m_Found) {
    this.m_BackRow = this.m_Titles.length;
    this.AddOther("THIS PAGE BACK TO STANDARD", undefined);
  } else if (this.m_Titles.length == 0) {
    this.AddOther("THIS SERVER HAS NO SUCH RULES", undefined);
  }
};

// The rules this server has: one the game settings don't have has no value.
P.AddRule = function(key, unit, digits, low, high, title) {
  var slot = _global.acrRuleSlot(key);
  this.m_SlotVar.SetVar(slot, 1);
  if (!(this.m_ValueVar.RefreshAndGetVar() >= 0)) { return; }
  var standard = this.m_StandardVar.RefreshAndGetVar();
  this.m_Titles.push(title);
  this.m_Labels.push(undefined);
  this.m_Min.push(low);
  this.m_Max.push(high);
  this.m_Step.push(1);
  this.m_Slots.push(slot);
  this.m_Units.push(unit);
  this.m_Digits.push(digits);
  this.m_Standard.push(standard);
  this.m_Back.push(false);
  this.m_Go.push(undefined);
  this.m_Presets.push(this.MakePresets(unit, digits, low, high, standard));
};
// A row that is no rule: with a page to go to, or NO and YES.
P.AddOther = function(title, go) {
  this.Words(title, ["NO", "YES"]);
  this.m_Slots.push(-1);
  this.m_Units.push("");
  this.m_Digits.push(0);
  this.m_Standard.push(0);
  this.m_Back.push(false);
  this.m_Go.push(go);
};

// What a list offers. CUSTOM... comes after it where it doesn't already have everything (HasCustom).
P.MakePresets = function(unit, digits, low, high, standard) {
  var list = [];
  var one = 1;
  var k = 0;
  while (k < digits) {
    one = one * 10;
    k = k + 1;
  }
  var fixed = [];
  if (unit == "b") { fixed = [0, 1]; }
  if (unit == "%") { fixed = [0, 10, 25, 50, 75, 100, 150, 200, 300, 500]; }
  if (unit == "x") { fixed = [0, 10, 25, 50, 75, 100, 150, 200, 300, 500]; }
  if (unit == "t") { fixed = [60, 180, 300, 480, 600, 900, 1200, 1800, 3600]; }
  if (unit == "M") { fixed = [1, 2, 5, 10, 30, 60, 120]; }
  if (unit == "o" || (unit == "n" && high <= 10)) {
    k = low;
    while (k <= high) {
      fixed.push(k);
      k = k + 1;
    }
  }
  if (fixed.length == 0) {
    if (standard > 0) {  // parts and multiples of the game's own
      var parts = [25, 50, 75, 150, 200, 300, 500];
      k = 0;
      while (k < parts.length) {
        var v = standard * parts[k] / 100;
        var round = 1;  // no 1.63 S, 22.5 S or 1333: whole ones from 10 on, fives from 50 on...
        if (one == 100 && v >= 100) { round = 10; }
        if (v >= 10 * one) { round = one; }
        if (v >= 50 * one) { round = 5 * one; }
        if (v >= 1000 * one) { round = 50 * one; }
        if (v >= 10000 * one) { round = 500 * one; }
        fixed.push(Math.floor(v / round + 1 / 2) * round);
        k = k + 1;
      }
      fixed.push(0);
    } else {
      var steps = [0, 1, 2, 3, 5, 10, 20, 60, 200, 1000];
      k = 0;
      while (k < steps.length) {
        fixed.push(steps[k] * one);
        k = k + 1;
      }
    }
  }
  k = 0;
  while (k < fixed.length) {
    if (fixed[k] >= low && fixed[k] <= high) { this.PutInto(list, fixed[k]); }
    k = k + 1;
  }
  this.PutInto(list, standard);
  return list;
};
P.PutInto = function(list, v) {
  var at = list.length;
  while (at > 0 && list[at - 1] >= v) { at = at - 1; }
  if (list[at] != v) { list.splice(at, 0, v); }
};
P.HasCustom = function(i) {
  var unit = this.m_Units[i];
  return this.m_Slots[i] >= 0 && unit != "b" && unit != "o" && !(unit == "n" && this.m_Max[i] <= 10);
};

P.Number = function(i, v) {
  var one = 1;
  var k = 0;
  var unit = this.m_Units[i];
  if (unit == "t") {
    var seconds = v % 60;
    var zero = "";
    if (seconds < 10) { zero = "0"; }
    return Math.floor(v / 60) + ":" + zero + seconds;
  }
  if (unit == "x") { return "" + v; }  // two decimals, so it already is percent
  while (k < this.m_Digits[i]) {
    one = one * 10;
    k = k + 1;
  }
  var part = v % one;
  if (part == 0) { return "" + Math.floor(v / one); }
  if (one == 100 && part % 10 == 0) {
    part = part / 10;
  } else if (one == 100 && part < 10) {
    part = "0" + part;
  }
  return Math.floor(v / one) + "." + part;
};
P.acrLabel = P.Label;
P.Label = function(i, v) {
  if (this.m_Slots[i] < 0) { return this.acrLabel(i, v); }
  var unit = this.m_Units[i];
  var standard = v == this.m_Standard[i];
  if (standard && (unit == "%" || unit == "o")) { return "STANDARD"; }
  var text = this.Number(i, v);
  if (unit == "b") {
    text = "OFF";
    if (v == 1) { text = "ON"; }
  }
  if (unit == "s") { text = text + " S"; }
  if (unit == "m") { text = text + " M"; }
  if (unit == "M") { text = text + " MIN"; }
  if (unit == "x" || unit == "%") { text = text + "%"; }
  if (standard && text.length < 8) { text = text + " (STANDARD)"; }  // more would run into the open list
  return text;
};
// Typed numbers: decimals where the rule has them, and 9:30 or 9 for a time.
P.acrReadNumber = P.ReadNumber;
P.ReadNumber = function(text) {
  var i = this.m_Custom;
  var unit = this.m_Units[i];
  var digits = this.m_Digits[i];
  if (unit == "x") { digits = 0; }
  if (unit != "t" && digits == 0) { return this.acrReadNumber(text.split("%")[0]); }
  var parts = text.split(",").join(".").split(":").join(".").split(".");
  if (parts.length > 2) { return -1; }
  var whole = this.acrReadNumber(parts[0]);
  if (whole < 0 && (parts[0] != "" || parts.length < 2)) { return -1; }
  if (whole < 0) { whole = 0; }
  var part = 0;
  if (unit == "t") {
    if (parts.length == 2) { part = this.acrReadNumber(parts[1]); }
    if (part < 0) { return -1; }
    return whole * 60 + part;
  }
  var k = 0;
  while (k < digits) {
    var c = 48;
    if (parts.length == 2 && k < parts[1].length) { c = parts[1].charCodeAt(k); }
    if (c < 48 || c > 57) { return -1; }
    whole = whole * 10 + c - 48;
    k = k + 1;
  }
  return whole;
};

P.Get = function(i) {
  if (this.m_Slots[i] < 0) {
    if (i == this.m_BackRow) { return 0; }
    return -1;
  }
  this.m_SlotVar.SetVar(this.m_Slots[i], 1);
  return this.m_ValueVar.RefreshAndGetVar();
};
P.ReadValues = function() {
  this.m_Ready = this.m_ReadyVar.RefreshAndGetVar() == 1;
  this.m_Changed = false;
  if (!this.m_Found) {  // the client may only have got them now
    this.Setup();
    if (this.m_Found) {
      this.Arrange();
      this.m_List.SelectFirstFocusable();
    }
  }
  var i = 0;
  while (i < this.m_Titles.length) {
    this.m_Back[i] = false;
    this.m_Edited[i] = false;
    this.m_Seen[i] = this.Get(i);
    this.SetValue(i, this.m_Seen[i]);
    i = i + 1;
  }
};
P.Follow = function() {
  if (!this.m_Found || (this.m_ReadyVar.RefreshAndGetVar() == 1) != this.m_Ready) {
    this.ReadValues();
    return;
  }
  var i = 0;
  while (i < this.m_Values.length) {
    var v = this.Get(i);
    if (v != this.m_Seen[i]) {
      this.m_Seen[i] = v;
      this.SetValue(i, v);
    }
    i = i + 1;
  }
};
P.acrSetValue = P.SetValue;
P.SetValue = function(i, v) {
  if (v == this.m_Standard[i] || v == this.m_Seen[i]) {  // may lie outside of what can be chosen
    this.m_Values[i] = v;
    var r = i - this.m_Shift;
    if (r >= 0 && r < this.m_Rows.length) { this.Draw(r); }
    return;
  }
  this.acrSetValue(i, v);
};

// A row that leads to another page has no box for a value.
P.acrDraw = P.Draw;
P.Draw = function(r) {
  this.acrDraw(r);
  var row = this.m_Rows[r];
  var go = this.m_Go[this.m_Shift + r];
  row.m_Label._visible = go == undefined;
  row.m_Go = go;
  row.DisplayList = row.acrDisplayList;
  if (go != undefined) {
    row.DisplayList = function() {
      this.DispatchEvent(Common.Utils.Event.KEY_UNLOCK_INPUTS);
      this.m_Page.GoOn(this.m_Go);
    };
  }
};
P.GoOn = function(page) {
  if (this.m_PopupOpened) { return; }
  this.m_Next = page;
  this.goBackPage();  // asks first if something was changed
};
P.Leave = function() {
  var next = this.m_Next;
  this.m_Next = undefined;
  if (next == undefined) { this.m_Tree.PopPage(); } else { this.m_Tree.GotoPage(next); }
};

P.Changed = function(i, v) {
  var k = 0;
  if (i != this.m_BackRow) {
    this.m_Back[i] = false;
    if (this.m_BackRow >= 0) { this.SetValue(this.m_BackRow, 0); }
    return;
  }
  while (k < this.m_Slots.length) {
    if (this.m_Slots[k] >= 0) {
      this.m_Back[k] = v == 1;
      this.m_Edited[k] = false;
      if (v == 1) { this.SetValue(k, this.m_Standard[k]); } else { this.SetValue(k, this.m_Seen[k]); }
    }
    k = k + 1;
  }
};
P.IsEdited = function(i) {
  if (this.m_Slots[i] < 0) { return false; }
  return (this.m_Back[i] && this.m_Seen[i] != this.m_Standard[i]) || (this.m_Edited[i] && this.m_Values[i] != this.m_Seen[i]);
};
P.Ask = function() {
  var any = false;
  var i = 0;
  while (i < this.m_Slots.length) {
    if (this.IsEdited(i)) { any = true; }
    i = i + 1;
  }
  if (!any) {
    this.OnRefuse();
    return;
  }
  this.AskFor(this.m_Name);
};
P.AskFor = function(title) {
  this.m_PopupOpened = true;
  var L = Common.Localization.LocalizationManagerBase;
  Popups.PopupController.__get__Instance().AddPopup("ACR_RULES", title,
      "Change the rules for everyone on this server? Most of them count within seconds, also in a running match. Rounds count from the next one, player numbers after the match.",
      L.OK.text, L.CANCEL.text, this, this.OnConfirm, this.OnRefuse);
};
P.OnConfirm = function() {
  var i = 0;
  while (i < this.m_Slots.length) {
    if (this.IsEdited(i)) {
      this.m_SlotVar.SetVar(this.m_Slots[i], 1);
      if (this.m_Back[i]) { this.m_ValueVar.SetVar(-1, 1); } else { this.m_ValueVar.SetVar(this.m_Values[i], 1); }
    }
    i = i + 1;
  }
  this.m_ApplyVar.SetVar(1, 1);
  this.OnRefuse();
};

// The client's number for a rule. Its key goes over letter by letter, once.
_global.acrSlots = new Object();
_global.acrRuleSlot = function(key) {
  var slot = _global.acrSlots[key];
  if (slot != undefined) { return slot; }
  var letters = new Common.Data.SimpleDataVar("ACR_RULE_KEY", 1, 0);
  var i = 0;
  while (i < key.length) {
    letters.SetVar(i * 65536 + key.charCodeAt(i), 1);
    i = i + 1;
  }
  slot = _global.acrValue("ACR_RULE_SLOT");
  _global.acrSlots[key] = slot;
  return slot;
};

// ALL RULES BACK TO STANDARD.
_global.Menu.GamePages.feAcrReset = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrReset, Menu.GamePages.feAcrBots);
P = Menu.GamePages.feAcrReset.prototype;
P.Setup = function() {
  this.m_Vars = this.MakeVars("ACR_MATCH_", ["RESET"]);
  this.Clear();
  this.Words("ALL RULES BACK TO STANDARD", ["NO", "YES"]);
};
P.Changed = function(i, v) { };
P.AskFor = Menu.GamePages.feAcrRules.prototype.AskFor;
P.Ask = function() {
  if (this.m_Values[0] == 1) { this.AskFor("ALL RULES BACK TO STANDARD"); } else { this.OnRefuse(); }
};

// EACH ABILITY and so on: the page the game picks an ability with for a set. Here it leads to that ability's rules.
_global.Menu.GamePages.feAcrPick = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrPick, Menu.Main.Customize.feCustomizeAbilitySet_AbilitySelection);
P = Menu.GamePages.feAcrPick.prototype;

P.OnInit = function(params) {
  var E = Common.Utils.Event;
  this.myTree = params.pageTree;
  this.m_Kind = _global.acrPages[params.nodeName];
  this.m_Pannel = this.m_View.AbilityContainer;
  this.myAbilityList = this.m_View.AbilityList;
  // Everything can be picked here, also what this player hasn't unlocked or bought.
  var all = Common.Data.ServiceManager.__get__Instance().abilityService.GetAbilitiesByType(this.m_Kind);
  var shown = [];
  var i = 0;
  while (i < all.length) {
    var Copy = function() { };
    Copy.prototype = all[i];
    var copy = new Copy();
    copy.isLocked = "0";
    copy.usable = "1";
    copy.canBePurchased = "0";
    copy.isNew = "0";
    if (_global.acrAbilityKey(copy) != undefined) { shown.push(copy); }
    i = i + 1;
  }
  this.myAbilityList.SetCanBeAssigned(true);
  this.myAbilityList.SetUnlockableArray(shown);
  this.myAbilityList.SelectUnlockable("");
  this.myAbilityList.AddEventListener(E.VALIDATE, this.ValidateAbility, this);
  this.myAbilityList.AddEventListener(E.CANCEL, this.GoBack, this);
  this.myAbilityList.AddEventListener(E.INDEX_CHANGED, this.UpdateAbility, this);
  this.myAbilityList.AddEventListener(E.WALL_ALPHA_UPDATE, this.UpdateAlpha, this);
  this.SetFocus(this.myAbilityList);
  this.UpdateAbility();
};
P.UpdateAbility = function() { this.m_Pannel.__set__ability(this.myAbilityList.GetFocusedUnlockable()); };
P.ValidateAbility = function() {
  var ability = this.myAbilityList.GetFocusedUnlockable();
  var key = _global.acrAbilityKey(ability);
  if (key == undefined) { return; }
  _global.acrAbility = key;
  var params = new Object();
  params.LocalizedName = ability.Get_name().toUpperCase();
  _global.acrPages["AcrAbility" + this.m_Kind].title = params.LocalizedName;
  this.myTree.GotoPage("AcrAbility" + this.m_Kind, params);
};
_global.acrAbilityKey = function(ability) {
  var rows = _global.acrRows("ability ids");
  var id = ability.Get_ID();
  var i = 0;
  while (i < rows.length) {
    if (rows[i][1] == id) { return rows[i][0]; }
    i = i + 1;
  }
  return undefined;
};

// BOT OPTIONS: the same for the one bot picked in a list of players.
_global.Menu.GamePages.feAcrBot = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrBot, Menu.GamePages.feAcrBots);
P = Menu.GamePages.feAcrBot.prototype;

P.Setup = function() {
  var names = ["OWN", "DIFFICULTY", "ATTACK", "SET", "NOTICE", "STEALTH", "REACTION", "ABILITIES", "BREAKERS", "CLIMBS", "HIDE",
               "CHECK"];
  this.m_AllVars = this.MakeVars("ACR_MATCH_", names);
  this.m_Vars = this.MakeVars("ACR_BOT_", names);
  this.m_BotName = _global.acrBotName;
  this.Clear();
  this.Words("SETTINGS", ["AS ALL BOTS", "ITS OWN"]);
  this.AddDifficulty();
  this.Words("ATTACKS", ["OFF", "ON"]);
  this.AddSet(false);
  this.AddDials();
};

P.acrReadValues = P.ReadValues;
P.ReadValues = function() {
  _global.acrPickBot(this.m_BotName);
  this.acrReadValues();
};
P.acrFollow = P.Follow;
P.Follow = function() {
  _global.acrPickBot(this.m_BotName);
  this.acrFollow();
};

P.acrChanged = P.Changed;
P.Changed = function(i, v) {
  if (i == 0) {
    if (v == 0) {  // back to what all bots have; its ability set stays
      var k = 1;
      while (k < this.m_Values.length) {
        if (k != 3) { this.SetValue(k, this.m_AllVars[k].RefreshAndGetVar()); }
        k = k + 1;
      }
    }
    return;
  }
  this.acrChanged(i, v);
  if (i != 3 && this.m_Values[0] == 0) {
    // From now on its own: also what it only had because all bots have it.
    var n = 1;
    while (n < this.m_Values.length) {
      if (n != 3) { this.m_Edited[n] = true; }
      n = n + 1;
    }
    this.SetValue(0, 1);
  }
};
P.acrOnConfirm = P.OnConfirm;
P.OnConfirm = function() {
  _global.acrPickBot(this.m_BotName);
  if (this.m_Values[0] == 0 && this.m_Edited[0]) {
    var i = 1;
    while (i < this.m_Values.length) {
      if (i != 3) { this.m_Edited[i] = false; }
      i = i + 1;
    }
  }
  this.acrOnConfirm();
};
// Back to the list of players it came from.
P.Leave = function() {
  var C = Menu.MenuController.__get__Instance();
  C.m_GamePages.GotoPage("Root");
  C.FocusContainer(C.m_MainPages);
};

// The client's side of a bot: its values are those of the bot picked last. The name goes over letter by letter.
_global.acrPickBot = function(name) {
  if (_global.acrPick == undefined) { _global.acrPick = new Common.Data.SimpleDataVar("ACR_BOT_PICK", 1, 0); }
  var i = 0;
  while (i < name.length) {
    _global.acrPick.SetVar(i * 65536 + name.charCodeAt(i), 1);
    i = i + 1;
  }
};
_global.acrValue = function(name) {
  var v = new Common.Data.SimpleDataVar(name, 1, 0);
  return v.RefreshAndGetVar();
};

// The lists of players (pause menu, lobby): what the game offers for a player, and for a bot BOT OPTIONS, TELEPORT NEAR YOU and REMOVE BOT
// after SHOW TEMPLAR PROFILE; on a free slot ADD BOT. Only if the server lets this player change the bots.
P = Common.Data.Components.PlayerInterractionList.prototype;
P.acrUpdate = P.update;
P.update = function() {
  this.acrUpdate();
  this.acrCanAdd = false;
  if (this.m_listType != 0) { return; }  // friends, invitations...
  var L = Common.Localization.LocalizationManagerBase;
  var ours = [];
  if (this.m_Target == undefined) {
    var bots = _global.acrValue("ACR_MATCH_BOTS");
    if (_global.acrValue("ACR_MATCH_READY") != 1 || bots < 0 || bots > 6) { return; }
    this.acrCanAdd = true;
    ours.push(this.acrAction(102, "ADD BOT"));
    if (Common.Data.Components.PlayerInterractionList.LocalPlayerHasRightsToInvite()) {
      ours.push(this.acrAction(Common.Data.Components.PlayerInterractionList.OPEN_INVITE_DIALOG, L.INVITE_FRIEND.text));
    }
  } else {
    var name = this.m_Target.__get__name();
    if (name == undefined || name.length < 1) { return; }
    _global.acrPickBot(name);
    if (_global.acrValue("ACR_BOT_READY") != 1) { return; }
    ours.push(this.acrAction(100, "BOT OPTIONS"));
    if (_global.acrValue("ACR_MATCH_BOTS") >= 0) { ours.push(this.acrAction(103, "TELEPORT NEAR YOU")); }
    ours.push(this.acrAction(101, "REMOVE BOT"));
  }
  var all = [];
  var k = 0;
  while (k < this.m_ActionsArray.length) {
    all.push(this.m_ActionsArray[k]);
    if (this.m_ActionsArray[k].Action == Common.Data.Components.PlayerInterractionList.SHOW_TEMPLARCARD) {
      while (ours.length > 0) { all.push(ours.shift()); }
    }
    k = k + 1;
  }
  while (ours.length > 0) { all.push(ours.shift()); }
  this.m_ActionsArray = all;
  // As the game fills them.
  k = 0;
  while (k < Common.Data.Components.PlayerInterractionList.NUM_BUTTONS_MAX) {
    var b = this["Button" + k];
    if (k < all.length) {
      b.__set__unused(!this.m_HasFocus);
      b.__set__text(all[k].Localized);
      b.__set__enable(this.m_HasFocus == false || all[k].Available);
      b.__set__focusable(all[k].Available);
      b.UpdateContent();
      b.Show();
    } else {
      b.__set__enable(false);
      b.__set__focusable(false);
      b.Hide();
    }
    k = k + 1;
  }
  this.BackGround.gotoAndStop(all.length);
  if (this.GetFocusedWidget() == undefined) { this.SelectFirstFocusable(); }
};
P.acrAction = function(action, text) {
  var a = new Object();
  a.Action = action;
  a.Localized = text;
  a.Available = true;
  return a;
};
P.acrCanShow = P.CanShow;
P.CanShow = function() { return this.acrCanShow() || this.acrCanAdd; };  // updates the list first
P.acrCanImmediateValidate = P.CanImmediateValidate;
P.CanImmediateValidate = function() { return !this.acrCanAdd && this.acrCanImmediateValidate(); };

P.acrValidate = P.CustomValidate;
P.CustomValidate = function(type) {
  var action = this.m_ActionsArray[this.m_Index].Action;
  if (!(action >= 100)) {
    this.acrValidate(type);
    return;
  }
  var name = this.m_Target.__get__name();
  this.DispatchEvent(Common.Utils.Event.KEY_UNLOCK_INPUTS);
  if (action == 100) {
    _global.acrBotName = name;
    var C = Menu.MenuController.__get__Instance();
    var params = new Object();
    params.LocalizedName = "BOT OPTIONS: " + name.toUpperCase();
    C.FocusContainer(C.m_GamePages);
    C.m_GamePages.GotoPage("AcrBot", params);
  }
  if (action == 101) {
    _global.acrPickBot(name);
    var remove = new Common.Data.SimpleDataVar("ACR_BOT_REMOVE", 1, 0);
    remove.SetVar(1, 1);
  }
  if (action == 103) {
    _global.acrPickBot(name);
    var bring = new Common.Data.SimpleDataVar("ACR_BOT_BRING", 1, 0);
    bring.SetVar(1, 1);
  }
  if (action == 102) {
    var add = new Common.Data.SimpleDataVar("ACR_BOT_ADD", 1, 0);
    add.SetVar(1, 1);
  }
};

// A free slot can be opened for ADD BOT too, not only by who may invite.
P = Common.Data.Components.GamerList.prototype;
P.acrProcessContext = P.ProcessContext;
P.ProcessContext = function(context) {
  this.acrProcessContext(context);
  if (this.GetFocusedPlayer() != undefined) { return; }
  this.m_InterractionList.update();
  if (this.m_InterractionList.acrCanAdd) {
    this.__set__enable(true);
    context.ActivateButton(Common.Framework.BaseTypes.PadState.VALIDATE, true);
    context.SetButtonString(Common.Framework.BaseTypes.PadState.VALIDATE, "ADD BOT");
  }
};
