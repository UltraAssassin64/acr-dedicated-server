// "LEVELS AND CREDITS", our page in the game's Data Hub (F2) > Templar Profile. It borrows the graphics
// options' layout, keeps four of its rows (the last one is CONFIRM) and hides the rest. tools/menu_compile.py turns this into
// client/injector/menu_page.inc, which the client adds to the game's menu while it loads.

var W = Common.Framework.Widgets;
var Tree = Common.Framework.Pages.PagesTree;

// A new entry at the bottom of the Templar Profile menu.
Tree.PagesTree.prototype.acrLoadTree = Tree.PagesTree.prototype.LoadTree;
Tree.PagesTree.prototype.LoadTree = function(xml) {
  this.acrLoadTree(xml);
  var menu = this.GetPageNode("TemplarProfile");
  if (menu == undefined || this.GetPageNode("AcrLevels") != undefined) { return; }
  var node = new Tree.PageNode("PageNode");
  node.__set__PageName("AcrLevels");
  node.__set__ClassName("Menu.GamePages.feAcrLevels");
  node.__set__Asset("feGraphicsOptions");
  node.__set__State("ENABLED");
  node.__set__LocalizedName("LEVELS AND CREDITS");
  menu.AddChild(node);
  this.m_Tree["AcrLevels"] = node;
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

P.OnInit = function(params) {
  var E = Common.Utils.Event;
  this.m_Tree = params.pageTree;
  this.m_PopupOpened = false;
  this.m_AcrLevels = true;
  this.m_Custom = -1;
  this.m_CustomText = "Custom...";
  this.m_Titles = ["Level", "Prestige", "Credits"];
  this.m_Presets = [[1, 5, 10, 15, 20, 25, 30, 35, 40, 45, 50], [0, 1, 2, 3, 4, 5, 10, 25, 50, 75, 99],
                    [0, 500, 1000, 2500, 5000, 10000, 25000, 50000, 100000, 1000000]];
  this.m_Min = [1, 0, 0];
  this.m_Max = [50, 99, 999999999];
  this.m_Step = [1, 1, 500];
  this.m_Vars = [new Common.Data.SimpleDataVar("ACR_PROFILE_LEVEL", 1, 0),
                 new Common.Data.SimpleDataVar("ACR_PROFILE_PRESTIGE", 1, 0),
                 new Common.Data.SimpleDataVar("ACR_PROFILE_CREDITS", 1, 0)];
  this.m_ReadyVar = new Common.Data.SimpleDataVar("ACR_PROFILE_READY", 1, 0);
  this.m_ApplyVar = new Common.Data.SimpleDataVar("ACR_PROFILE_APPLY", 1, 0);
  this.m_Rows = [];
  this.m_Values = [0, 0, 0];
  this.m_List = this.m_View.cp_OptionList;
  this.m_View.cp_ScrollHolder._visible = false;
  var i = 0;
  while (i < this.m_List.GetListLength()) {
    var row = this.m_List.GetItem(i);
    if (this.m_Rows.length < 3 && row instanceof W.MultiChoiceButton) {
      row._y = this.m_Rows.length * 36;
      row.__set__text(this.m_Titles[this.m_Rows.length]);
      row.AddEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
      this.m_Rows.push(row);
    } else if (this.m_Confirm == undefined && row instanceof W.MultiChoiceButton) {
      // CONFIRM: a row without a value, which goes back instead of opening its list.
      row._y = 3 * 36;
      row.__set__text("CONFIRM");
      row.m_ChoiceArray = [""];
      row.m_CurrentIndex = 0;
      row.m_Label.__set__text("");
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
  this.m_List.SelectFirstFocusable();
  this.m_List.AddEventListener(E.CANCEL, this.goBackPage, this);
  this.m_List.AddEventListener(E.KEY_PRESS, this.OnKey, this);
  this.ReadValues();
};

// What the server has now. Also when the page opens for real: it is created for its preview.
P.ReadValues = function() {
  this.m_Ready = this.m_ReadyVar.RefreshAndGetVar() == 1;
  this.m_Changed = false;
  var i = 0;
  while (i < this.m_Rows.length) {
    this.SetValue(i, this.m_Vars[i].RefreshAndGetVar());
    i = i + 1;
  }
};

P.OnDisplayFull = function() {
  if (!this.m_Changed && !this.m_PopupOpened) { this.ReadValues(); }
};

// Shows a value and offers it among the presets, so that the list opens on it.
P.SetValue = function(i, v) {
  if (v > this.m_Max[i]) { v = this.m_Max[i]; }
  if (v < this.m_Min[i]) { v = this.m_Min[i]; }
  this.m_Values[i] = v;
  var row = this.m_Rows[i];
  var presets = this.m_Presets[i];
  var choices = [];
  var at = -1;
  var k = 0;
  while (k < presets.length) {
    if (at < 0 && v <= presets[k]) {
      at = choices.length;
      if (v < presets[k]) { choices.push("" + v); }
    }
    choices.push("" + presets[k]);
    k = k + 1;
  }
  if (at < 0) {
    at = choices.length;
    choices.push("" + v);
  }
  choices.push(this.m_CustomText);
  if (!this.m_Ready) {
    choices = ["-"];
    at = 0;
  }
  row.m_OptionList.RemoveAllWidgets();
  row.m_OptionList.m_Index = -1;
  row.m_OptionList.m_FocusedWidget = undefined;
  row.m_ChoiceArray = choices;
  row.m_CurrentIndex = at;
  row.m_Label.__set__text(choices[at]);
};

// The game keeps one XP total: below level 50 there is no prestige, and with prestige the level is 50.
P.Change = function(i, v) {
  if (!this.m_Ready || v == this.m_Values[i]) { return; }
  this.m_Changed = true;
  this.m_Values[i] = v;
  if (i == 0 && v < 50 && this.m_Values[1] > 0) { this.SetValue(1, 0); }
  if (i == 1 && v > 0 && this.m_Values[0] < 50) { this.SetValue(0, 50); }
};

P.OnChosen = function() {
  var i = this.m_List.GetIndex();
  var k = 0;
  while (k < this.m_Rows.length) {
    if (this.m_Rows[k] == this.m_List.GetItem(i)) {
      var chosen = this.m_Rows[k].m_ChoiceArray[this.m_Rows[k].m_CurrentIndex];
      if (chosen == this.m_CustomText) { this.AskCustom(k); } else { this.Change(k, Number(chosen)); }
    }
    k = k + 1;
  }
};

// "Custom...": type the value. The popup calls RenameAbilitySet on OK, then RefreshListIndex, also on Cancel.
P.AskCustom = function(k) {
  if (!this.m_Ready || this.m_PopupOpened) { return; }
  this.m_PopupOpened = true;
  this.m_Custom = k;
  var L = Common.Localization.LocalizationManagerBase;
  var C = Popups.PopupController;
  var extra = new Object();
  extra.SlotSelectionPage = this;
  C.__get__Instance().AddPopupOfType(C.POPUP_RENAME_ABILITY_SLOT, "ACR_LEVELS_CUSTOM",
      this.m_Titles[k] + " (" + this.m_Min[k] + " to " + this.m_Max[k] + ")", "" + this.m_Values[k],
      L.OK.text, L.CANCEL.text, null, null, null, null, null, null, null, extra);
};

P.RenameAbilitySet = function(text) {
  var v = this.ReadNumber(text);
  var k = this.m_Custom;
  if (k < 0 || v < 0) { return; }
  if (v > this.m_Max[k]) { v = this.m_Max[k]; }
  if (v < this.m_Min[k]) { v = this.m_Min[k]; }
  this.Change(k, v);
};

P.RefreshListIndex = function() {
  var k = this.m_Custom;
  this.m_Custom = -1;
  this.m_PopupOpened = false;
  if (k >= 0) { this.SetValue(k, this.m_Values[k]); }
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

P.OnKey = function(type, key) {
  var S = Common.Framework.BaseTypes.PadState;
  var d = 0;
  if (key == S.LEFT) { d = -1; }
  if (key == S.RIGHT) { d = 1; }
  if (d == 0 || !this.m_Ready || this.m_PopupOpened) { return; }
  var item = this.m_List.GetItem(this.m_List.GetIndex());
  var k = 0;
  while (k < this.m_Rows.length) {
    if (this.m_Rows[k] == item && !item.m_IsDropDownOpen) {
      var v = this.m_Values[k] + d * this.m_Step[k];
      if (v > this.m_Max[k]) { v = this.m_Max[k]; }
      if (v < this.m_Min[k]) { v = this.m_Min[k]; }
      this.Change(k, v);
      this.SetValue(k, v);
    }
    k = k + 1;
  }
};

P.goBackPage = function() {
  if (this.m_PopupOpened) { return; }
  if (!this.m_Changed) {
    this.m_Tree.PopPage();
    return;
  }
  this.m_PopupOpened = true;
  var L = Common.Localization.LocalizationManagerBase;
  Popups.PopupController.__get__Instance().AddPopup("ACR_LEVELS", "LEVELS AND CREDITS",
      "Change your profile to level " + this.m_Values[0] + ", prestige " + this.m_Values[1] + " and " +
      this.m_Values[2] + " credits?", L.OK.text, L.CANCEL.text, this, this.OnConfirm, this.OnRefuse);
};

P.OnConfirm = function() {
  var i = 0;
  while (i < 3) {
    this.m_Vars[i].SetVar(this.m_Values[i], 1);
    i = i + 1;
  }
  this.m_ApplyVar.SetVar(1, 1);
  this.OnRefuse();
};

P.OnRefuse = function() {
  this.m_PopupOpened = false;
  this.m_Changed = false;
  this.m_Tree.PopPage();
};

P.OnDestroy = function() {
  var E = Common.Utils.Event;
  this.m_List.RemoveEventListener(E.CANCEL, this.goBackPage, this);
  this.m_List.RemoveEventListener(E.KEY_PRESS, this.OnKey, this);
  var i = 0;
  while (i < this.m_Rows.length) {
    this.m_Rows[i].RemoveEventListener(E.KEY_UNLOCK_INPUTS, this.OnChosen, this);
    i = i + 1;
  }
};

P.MouseDownHandler = function() { this.m_List.MouseDownHandler(); };
P.MouseMoveHandler = function() { this.m_List.MouseMoveHandler(); };
P.MouseUpHandler = function() { this.m_List.MouseUpHandler(); };
P.MouseWheelHandler = function(delta) { this.m_List.MouseWheelHandler(delta); };
