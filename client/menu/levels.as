// Our pages in the game's Data Hub (F2): "LEVELS AND CREDITS" under Templar Profile, "SERVER SETTINGS" under Options
// with "BOTS" and "GAME RULES" in it, and "BOT OPTIONS" for one bot, which only opens from a list of players (pause menu, lobby). They borrow the graphics
// options' layout, keep some of its rows (the last one is CONFIRM) and hide the rest; settings that find no row are
// scrolled to. The other pages are the first one with other settings (Setup). tools/menu_compile.py turns this into
// client/injector/menu_page.inc, which the client adds to the game's menu while it loads.

var W = Common.Framework.Widgets;
var Tree = Common.Framework.Pages.PagesTree;

// A new entry at the bottom of a menu.
Tree.PagesTree.prototype.acrLoadTree = Tree.PagesTree.prototype.LoadTree;
Tree.PagesTree.prototype.LoadTree = function(xml) {
  this.acrLoadTree(xml);
  this.acrAddPage("TemplarProfile", "AcrLevels", "LEVELS AND CREDITS");
  this.acrAddPage("GameOptions", "AcrServer", "SERVER SETTINGS");
  this.acrAddPage("AcrServer", "AcrBots", "BOTS");
  this.acrAddPage("AcrServer", "AcrRules", "GAME RULES");
  if (this.GetPageNode("GameOptions") != undefined) {  // the other trees have a Root too
    this.acrAddPage("Root", "AcrBot", "BOT OPTIONS");
    this.GetPageNode("AcrBot").__set__State("HIDDEN");
  }
};
Tree.PagesTree.prototype.acrAddPage = function(under, name, title) {
  var menu = this.GetPageNode(under);
  if (menu == undefined || this.GetPageNode(name) != undefined) { return; }
  var node = new Tree.PageNode("PageNode");
  node.__set__PageName(name);
  if (name == "AcrServer") {  // a menu of its own
    node.__set__ClassName("Menu.Others.TreeNav");
    node.__set__Asset("TreeNav");
  } else {
    node.__set__ClassName("Menu.GamePages.fe" + name);
    node.__set__Asset("feGraphicsOptions");
  }
  node.__set__State("ENABLED");
  node.__set__LocalizedName(title);
  menu.AddChild(node);
  this.m_Tree[name] = node;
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
  this.Setup();
  this.m_Rows = [];     // the rows that show settings...
  this.m_RowAt = [];    // ...and their places in the list
  this.m_Choices = [];  // per row: the value behind each choice
  this.m_Values = [];   // per setting
  this.m_Edited = [];
  this.m_Shift = 0;     // the setting in the first row
  this.m_List = this.m_View.cp_OptionList;
  // The layout has at least four rows we can use, eight in the community's edit of the game's menu file.
  var i = 0;
  var fit = -1;
  while (i < this.m_List.GetListLength()) {
    if (this.m_List.GetItem(i) instanceof W.MultiChoiceButton) { fit = fit + 1; }
    i = i + 1;
  }
  if (fit > this.m_Titles.length) { fit = this.m_Titles.length; }
  i = 0;
  while (i < this.m_List.GetListLength()) {
    var row = this.m_List.GetItem(i);
    if (this.m_Rows.length < fit && row instanceof W.MultiChoiceButton) {
      row._y = this.m_Rows.length * 36;
      row.AddEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
      // The lists of the lower rows open higher up, or they would leave the screen.
      if (this.m_Rows.length > 3) { row.m_OptionList._y = row.m_OptionList._y - (this.m_Rows.length - 3) * 36; }
      this.m_Rows.push(row);
      this.m_RowAt.push(i);
    } else if (this.m_Confirm == undefined && row instanceof W.MultiChoiceButton) {
      // CONFIRM: a row without its box for a value, which goes back instead of opening its list.
      row._y = fit * 36;
      row.__set__text("CONFIRM");
      row.m_ChoiceArray = [""];
      row.m_CurrentIndex = 0;
      row.m_Label.__set__text("");
      row.m_Label._visible = false;
      row.m_Page = this;
      row.DisplayList = function() {
        this.DispatchEvent(Common.Utils.Event.KEY_UNLOCK_INPUTS);
        this.m_Page.goBackPage();
      };
      this.m_Confirm = row;
    } else {
      row.__set__focusable(false);
      row.Hide();
      row._y = -10000;
    }
    i = i + 1;
  }
  this.m_Hidden = this.m_Titles.length - fit;  // how far the settings scroll
  // The community's edit also has a scroll bar.
  this.m_View.cp_ScrollHolder._visible = this.m_Hidden > 0;
  this.m_Scroll = this.m_View.cp_ScrollHolder.cp_Scroll;
  this.m_List.SelectFirstFocusable();
  this.m_List.AddEventListener(E.CANCEL, this.goBackPage, this);
  this.m_List.AddEventListener(E.KEY_PRESS, this.OnKey, this);
  this.ReadValues();
  this.m_Alive = true;
  this.Tick();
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
  if (this.m_Labels[i] == undefined) { choices.push(this.m_CustomText); }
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
      this.m_Titles[i] + " (" + this.m_Min[i] + " TO " + this.m_Max[i] + ")", "" + this.m_Values[i],
      L.OK.text, L.CANCEL.text, null, null, null, null, null, null, null, extra);
};

P.RenameAbilitySet = function(text) {
  var v = this.ReadNumber(text);
  var i = this.m_Custom;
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
  if (this.m_Labels[i] != undefined) {  // the next word of the list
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
  while (r < this.m_Rows.length) {
    this.m_Rows[r].RemoveEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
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
  this.m_Vars = this.MakeVars("ACR_MATCH_", ["BOTS", "DIFFICULTY", "ATTACK", "NEAR", "SET", "NOTICE", "STEALTH", "REACTION",
                                             "ABILITIES", "BREAKERS", "CLIMBS", "HIDE", "CHECK"]);
  this.Clear();
  this.Words("BOTS IN THE MATCH", ["0", "1", "2", "3", "4", "5", "6", "7"]);
  this.AddDifficulty();
  this.Words("BOTS ATTACK", ["OFF", "ON"]);
  this.Add("BOTS STAY NEAR YOU", [0, 20, 40, 80, 150], ["OFF", "20 M", "40 M", "80 M", "150 M"], 500);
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
               "DISRUPTOR", "GHOST"];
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

// GAME RULES: rule_fields in src/services/rules.cpp, and what a match gives. The server puts the rules into the game
// settings it sends, and every player's client puts them into the running game (client/injector/rules.cpp).
_global.Menu.GamePages.feAcrRules = function(container, asset, params) {
  super(container, asset, params);
};
extends(Menu.GamePages.feAcrRules, Menu.GamePages.feAcrBots);
P = Menu.GamePages.feAcrRules.prototype;

P.Setup = function() {
  this.m_Vars = this.MakeVars("ACR_MATCH_", ["COOLDOWNS", "LENGTH", "ROUNDS", "PLAYERS", "MOST", "WAIT", "FINISH", "IDLE", "XP",
                                             "CREDITS", "RESET"]);
  this.Clear();
  this.Add("ABILITY COOLDOWNS", [10, 25, 50, 75, 100, 150, 200], ["10%", "25%", "HALF", "75%", "STANDARD", "X1.5", "DOUBLE"], 500);
  this.Add("MATCH LENGTH", [50, 75, 100, 150, 200, 300], ["HALF", "75%", "STANDARD", "X1.5", "DOUBLE", "TRIPLE"], 500);
  this.Add("ROUNDS PER MATCH", [0, 2, 3, 4, 6], ["STANDARD", "2", "3", "4", "6"], 6);
  this.Words("PLAYERS TO START", ["STANDARD", "1", "2", "3", "4", "5", "6", "7", "8"]);
  this.Add("MOST PLAYERS", [0, 2, 4, 6, 8], ["STANDARD", "2", "4", "6", "8"], 8);
  this.Add("WAIT FOR A NEW TARGET", [25, 50, 75, 100, 150, 200], ["25%", "HALF", "75%", "STANDARD", "X1.5", "DOUBLE"], 500);
  this.Add("GROUND FINISH TIME", [50, 100, 150, 200, 300], ["HALF", "STANDARD", "X1.5", "DOUBLE", "TRIPLE"], 500);
  this.Add("REMOVE IDLE PLAYERS AFTER", [0, 1, 2, 5, 10, 30, 120],
           ["STANDARD", "1 MINUTE", "2 MINUTES", "5 MINUTES", "10 MINUTES", "30 MINUTES", "2 HOURS"], 120);
  var times = ["NONE", "HALF", "STANDARD", "X1.5", "DOUBLE", "TRIPLE", "X5"];
  this.Add("XP", [0, 50, 100, 150, 200, 300, 500], times, 10000);
  this.Add("CREDITS", [0, 50, 100, 150, 200, 300, 500], times, 10000);
  this.Words("ALL BACK TO STANDARD", ["NO", "YES"]);
  this.m_Standard = [100, 100, 0, 0, 0, 100, 100, 0, 100, 100];
};
P.Changed = function(i, v) {
  var last = this.m_Standard.length;
  if (i != last) { return; }
  var k = 0;
  while (k < last && v == 1) {
    this.m_Edited[k] = false;
    this.SetValue(k, this.m_Standard[k]);
    k = k + 1;
  }
};
// XP and credits count at once, the rest needs a word.
P.Ask = function() {
  var rules = false;
  var i = 0;
  while (i < this.m_Edited.length) {
    if (this.m_Edited[i] && i != 8 && i != 9) { rules = true; }
    i = i + 1;
  }
  if (!rules) {
    this.OnConfirm();
    return;
  }
  this.m_PopupOpened = true;
  var L = Common.Localization.LocalizationManagerBase;
  Popups.PopupController.__get__Instance().AddPopup("ACR_RULES", "GAME RULES",
      "Change the rules for everyone on this server? Cooldowns and times change within seconds, also in a running match. Rounds change by the next round, player numbers after the match.",
      L.OK.text, L.CANCEL.text, this, this.OnConfirm, this.OnRefuse);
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

// The lists of players (pause menu, lobby): what the game offers for a player, and for a bot BOT OPTIONS and REMOVE BOT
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
