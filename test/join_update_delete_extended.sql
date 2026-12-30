-- Extended test cases for Multi-table UPDATE and DELETE
-- This file tests edge cases and scenarios not covered in the basic test

.echo on
.mode box
.header on

-- ========================================
-- Test 1: Three-table JOIN for UPDATE
-- ========================================
CREATE TABLE emp3(id INT PRIMARY KEY, name TEXT, dept_id INT, salary REAL);
CREATE TABLE dept3(id INT PRIMARY KEY, name TEXT, region_id INT);
CREATE TABLE region3(id INT PRIMARY KEY, name TEXT, bonus_rate REAL);

INSERT INTO emp3 VALUES(1, 'Alice', 10, 1000), (2, 'Bob', 20, 2000), (3, 'Charlie', 10, 1500);
INSERT INTO dept3 VALUES(10, 'Tech', 100), (20, 'HR', 200);
INSERT INTO region3 VALUES(100, 'North', 0.15), (200, 'South', 0.10);

-- Three-table UPDATE JOIN
UPDATE emp3 e
JOIN dept3 d ON e.dept_id = d.id
JOIN region3 r ON d.region_id = r.id
SET e.salary = e.salary * (1 + r.bonus_rate)
WHERE r.name = 'North';

SELECT * FROM emp3 ORDER BY id;

-- ========================================
-- Test 2: Three-table JOIN for DELETE
-- ========================================
CREATE TABLE items(id INT PRIMARY KEY, name TEXT, cat_id INT);
CREATE TABLE categories(id INT PRIMARY KEY, name TEXT, store_id INT);
CREATE TABLE stores(id INT PRIMARY KEY, name TEXT, status TEXT);

INSERT INTO items VALUES(1, 'Book', 10), (2, 'Pen', 20), (3, 'Pencil', 10);
INSERT INTO categories VALUES(10, 'Stationery', 100), (20, 'Office', 200);
INSERT INTO stores VALUES(100, 'Store A', 'closed'), (200, 'Store B', 'open');

-- Three-table DELETE JOIN
DELETE i FROM items i
JOIN categories c ON i.cat_id = c.id
JOIN stores s ON c.store_id = s.id
WHERE s.status = 'closed';

SELECT * FROM items ORDER BY id;

-- ========================================
-- Test 3: Self-join DELETE
-- ========================================
CREATE TABLE nodes(id INT PRIMARY KEY, name TEXT, parent_id INT);
INSERT INTO nodes VALUES(1, 'root', NULL), (2, 'child1', 1), (3, 'child2', 1), (4, 'grandchild', 2);

-- Delete nodes whose parent is 'child1'
DELETE n1 FROM nodes n1
JOIN nodes n2 ON n1.parent_id = n2.id
WHERE n2.name = 'child1';

SELECT * FROM nodes ORDER BY id;

-- ========================================
-- Test 4: Self-join UPDATE
-- ========================================
CREATE TABLE employees_hier(id INT PRIMARY KEY, name TEXT, manager_id INT, level INT);
INSERT INTO employees_hier VALUES(1, 'CEO', NULL, 1), (2, 'Manager1', 1, 0), (3, 'Manager2', 1, 0), (4, 'Worker', 2, 0);

-- Update level based on manager's level
UPDATE employees_hier e1
JOIN employees_hier e2 ON e1.manager_id = e2.id
SET e1.level = e2.level + 1;

SELECT * FROM employees_hier ORDER BY id;

-- ========================================
-- Test 5: Error case - try to update non-target table column
-- ========================================
CREATE TABLE err_t1(id INT PRIMARY KEY, val TEXT);
CREATE TABLE err_t2(id INT PRIMARY KEY, val TEXT);
INSERT INTO err_t1 VALUES(1, 'a'), (2, 'b');
INSERT INTO err_t2 VALUES(1, 'x'), (2, 'y');

-- This should fail: trying to update err_t2.val when target is err_t1
.print "The following UPDATE should fail with an error:"
UPDATE err_t1 t1
JOIN err_t2 t2 ON t1.id = t2.id
SET t2.val = 'should_fail';

-- ========================================
-- Test 6: USING clause with three tables (PostgreSQL style)
-- ========================================
CREATE TABLE orders(id INT PRIMARY KEY, customer_id INT, status TEXT);
CREATE TABLE customers(id INT PRIMARY KEY, name TEXT, region_id INT);
CREATE TABLE regions_status(id INT PRIMARY KEY, name TEXT, active INT);

INSERT INTO orders VALUES(1, 10, 'pending'), (2, 20, 'pending'), (3, 10, 'completed');
INSERT INTO customers VALUES(10, 'Customer A', 100), (20, 'Customer B', 200);
INSERT INTO regions_status VALUES(100, 'North', 1), (200, 'South', 0);

-- Delete orders from inactive regions using USING with multiple tables
DELETE FROM orders
USING customers c, regions_status r
WHERE orders.customer_id = c.id AND c.region_id = r.id AND r.active = 0;

SELECT * FROM orders ORDER BY id;

-- ========================================
-- Test 7: Complex WHERE with column name resolution
-- ========================================
CREATE TABLE products(id INT PRIMARY KEY, name TEXT, price REAL, supplier_id INT);
CREATE TABLE suppliers(id INT PRIMARY KEY, name TEXT, rating INT);

INSERT INTO products VALUES(1, 'Widget', 10.0, 100), (2, 'Gadget', 20.0, 200), (3, 'Doohickey', 15.0, 100);
INSERT INTO suppliers VALUES(100, 'Supplier A', 5), (200, 'Supplier B', 3);

-- UPDATE with complex WHERE referencing multiple tables
UPDATE products p
JOIN suppliers s ON p.supplier_id = s.id
SET p.price = p.price * 1.1
WHERE s.rating >= 5 AND p.price < 15.0;

SELECT * FROM products ORDER BY id;

-- DELETE with complex WHERE
DELETE p FROM products p
JOIN suppliers s ON p.supplier_id = s.id
WHERE s.rating < 5 AND p.price > 15.0;

SELECT * FROM products ORDER BY id;

-- ========================================
-- Test 8: Multiple columns with qualified names in SET
-- ========================================
CREATE TABLE accounts(id INT PRIMARY KEY, balance REAL, status TEXT, last_update TEXT);
CREATE TABLE transactions(account_id INT, amount REAL, type TEXT);

INSERT INTO accounts VALUES(1, 1000.0, 'active', 'old'), (2, 2000.0, 'active', 'old');
INSERT INTO transactions VALUES(1, 500.0, 'credit'), (1, 200.0, 'debit'), (2, 300.0, 'credit');

-- Update multiple columns with qualified names
UPDATE accounts a
JOIN (SELECT account_id, SUM(amount) as total FROM transactions GROUP BY account_id) t
  ON a.id = t.account_id
SET a.balance = a.balance + t.total, a.status = 'updated', a.last_update = 'now';

SELECT * FROM accounts ORDER BY id;

-- ========================================
-- Test 9: CROSS JOIN (Cartesian product prevention check)
-- ========================================
CREATE TABLE tags(id INT PRIMARY KEY, name TEXT);
CREATE TABLE items_tags(item_id INT, tag_id INT);

INSERT INTO tags VALUES(1, 'urgent'), (2, 'normal'), (3, 'low');
INSERT INTO items_tags VALUES(1, 1), (2, 2);

-- Ensure we don't get Cartesian product issues
CREATE TABLE tagged_items(id INT PRIMARY KEY, name TEXT);
INSERT INTO tagged_items VALUES(1, 'Task A'), (2, 'Task B'), (3, 'Task C');

DELETE ti FROM tagged_items ti
JOIN items_tags it ON ti.id = it.item_id
JOIN tags t ON it.tag_id = t.id
WHERE t.name = 'urgent';

SELECT * FROM tagged_items ORDER BY id;

.print ""
.print "=========================================="
.print "Extended tests completed successfully!"
.print "=========================================="
