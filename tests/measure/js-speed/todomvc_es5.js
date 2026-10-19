// TodoMVC-JavaScript-ES5's three steps (tests.mjs: Adding100Items,
// CompletingAllItems, DeletingAllItems) over fake_dom.js. The workload's own
// files (helpers, store, model, template, view, controller) are concatenated
// before this by run.sh; app.js is not, its Todo constructor is repeated here so
// each run starts from an empty list.
var TODO_BODY = '<section class="todoapp"><header class="header"><h1>todos</h1>'
    + '<input class="new-todo" placeholder="What needs to be done?" autofocus /></header>'
    + '<main class="main"><div class="toggle-all-container"><input class="toggle-all" type="checkbox" />'
    + '<label class="toggle-all-label" for="toggle-all">Mark all as complete</label></div>'
    + '<ul class="todo-list show-priority"></ul></main>'
    + '<footer class="footer"><span class="todo-count"></span><ul class="filters">'
    + '<li><a href="#/" class="selected">All</a></li><li><a href="#/active">Active</a></li>'
    + '<li><a href="#/completed">Completed</a></li></ul>'
    + '<button class="clear-completed">Clear completed</button></footer></section>';
var todoRun = 0;
var todoTexts = todos.ja;

function todoSteps() {
    fakeDom.reset(TODO_BODY);
    var storage = new app.Store("javascript-es5-" + todoRun++);
    var model = new app.Model(storage);
    var template = new app.Template();
    var view = new app.View(template);
    var controller = new app.Controller(model, view);
    controller.setView("");

    var newTodo = document.querySelector(".new-todo");
    for (var index = 0; index < 100; index++) {
        newTodo.value = todoTexts[index % todoTexts.length];
        newTodo.dispatchEvent(new Event("change", { bubbles: true, cancelable: true }));
        newTodo.dispatchEvent(new KeyboardEvent("keypress", { bubbles: true, cancelable: true, keyCode: 13, which: 13, key: "Enter" }));
    }
    var checkboxes = document.querySelectorAll(".toggle");
    for (var toggle = 0; toggle < 100; toggle++)
        checkboxes[toggle].click();
    var deleteButtons = document.querySelectorAll(".destroy");
    for (var remove = 99; remove >= 0; remove--)
        deleteButtons[remove].click();
    if (document.querySelectorAll(".todo-list li").length !== 0)
        throw new Error("todomvc: list not empty after delete");
}
// Sanity check before timing: 100 items appear.
(function () {
    fakeDom.reset(TODO_BODY);
    var controller = new app.Controller(new app.Model(new app.Store("check")), new app.View(new app.Template()));
    controller.setView("");
    var newTodo = document.querySelector(".new-todo");
    for (var index = 0; index < 100; index++) {
        newTodo.value = todoTexts[index % todoTexts.length];
        newTodo.dispatchEvent(new Event("change", { bubbles: true, cancelable: true }));
    }
    var count = document.querySelectorAll(".todo-list li").length;
    if (count !== 100)
        throw new Error("todomvc: expected 100 items, got " + count);
})();
addBenchmark("TodoMVC-ES5 (fake DOM, 3 steps)", function () {}, todoSteps, function () {}, 0);
